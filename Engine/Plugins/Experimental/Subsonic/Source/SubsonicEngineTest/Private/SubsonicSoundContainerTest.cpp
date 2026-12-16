// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ActiveSound.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "Components/ActorTestSpawner.h"
#include "CQTest.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "DSP/Dsp.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "Internationalization/Text.h"
#include "Metasound.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundSource.h"
#include "Sound/SoundModulationDestination.h"
#include "Sound/SoundSourceBus.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StandardDataStores/SubsonicActiveSoundDataStore.h"
#include "StandardDataStores/SubsonicActiveSoundInstance.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicBuiltInParameters.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicExecutor.h"
#include "SubsonicExecutorHost.h"
#include "SubsonicExecutorHostTestAction.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicHandles.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicValidation.h"
#include "HAL/PlatformTime.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace UE::Subsonic::Test
{
	namespace SoundContainerTestPrivate
	{
		USoundWave* MakeWave()
		{
			return NewObject<USoundWave>(GetTransientPackage());
		}

		FSoundContainerEntry MakeEntry(USoundWave* Wave)
		{
			FSoundContainerEntry Entry;
			Entry.SoundWave = Wave;
			return Entry;
		}

		template <typename ModeType>
		TInstancedStruct<FSoundContainerMode> MakeMode()
		{
			return TInstancedStruct<FSoundContainerMode>::Make<ModeType>();
		}

#if WITH_EDITOR
		// Play Sound's type is private to SubsonicEngine; tests reach it by name and its container by path.
		const UScriptStruct* FindPlaySoundStruct()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundPlay"));
		}

		FSoundContainer* FindContainer(TInstancedStruct<Core::FSubsonicEventActionBase>& Action, const FSoundContainerConsumer& Consumer)
		{
			const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), Action.GetScriptStruct(), Consumer.ContainerPath);
			const FStructProperty* ContainerProperty = CastField<FStructProperty>(Resolved.Property);
			return ContainerProperty && ContainerProperty->Struct == FSoundContainer::StaticStruct() ? static_cast<FSoundContainer*>(const_cast<void*>(Resolved.ValueAddress)) : nullptr;
		}

		// Switches a Play Sound action to its MetaSound kind, holding the MetaSound at Path, by reflection, as the kind is
		// private to SubsonicEngine: Context.Sound is the FInstancedStruct its TInstancedStruct wraps. Returns whether it did.
		bool SetPlaySoundMetaSound(TInstancedStruct<Core::FSubsonicEventActionBase>& Action, const FSoundContainerConsumer& Consumer, const FSoftObjectPath& Path)
		{
			const UScriptStruct* MetaSoundKind = FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.ActiveSoundPlaySound_MetaSound"));
			const Core::BindingUtils::FResolvedActionProperty Kind = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), Action.GetScriptStruct(), "Context.Sound");
			const FStructProperty* KindProperty = CastField<FStructProperty>(Kind.Property);
			if (!MetaSoundKind || !KindProperty || KindProperty->Struct != FInstancedStruct::StaticStruct() || !Kind.ValueAddress)
			{
				return false;
			}

			static_cast<FInstancedStruct*>(const_cast<void*>(Kind.ValueAddress))->InitializeAs(MetaSoundKind);
			const Core::BindingUtils::FResolvedActionProperty MetaSound = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), Action.GetScriptStruct(), Consumer.MetaSoundPath);
			const FSoftObjectProperty* SoftProperty = CastField<FSoftObjectProperty>(MetaSound.Property);
			if (!SoftProperty || !MetaSound.ValueAddress)
			{
				return false;
			}

			SoftProperty->SetPropertyValue(const_cast<void*>(MetaSound.ValueAddress), FSoftObjectPtr(Path));
			return true;
		}

		// A MetaSound Source a source builder builds, with a Float input named FloatInputName. It declares UE.Source and an
		// output format, so either action's MetaSound kind takes it. Its builder and it take names nothing else in the
		// transient package has: a MetaSound built under its builder's name collides with it, which is fatal.
		UMetaSoundSource* MakeSourceMetaSound(const FName FloatInputName)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
			FMetaSoundBuilderNodeInputHandle OnFinishedInput;
			TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
			UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSourceBuilder::StaticClass(), "SubsonicContainerTestBuilder"),
				OnPlayOutput, OnFinishedInput, AudioOutInputs, Result, EMetaSoundOutputAudioFormat::Mono, /*bIsOneShot*/ false);
			if (!Builder)
			{
				return nullptr;
			}

			FMetasoundFrontendLiteral DefaultValue;
			DefaultValue.Set(0.5f);
			Builder->AddGraphInputNode(FloatInputName, "Float", DefaultValue, Result);
			if (Result != EMetaSoundBuilderResult::Succeeded)
			{
				return nullptr;
			}
			return Cast<UMetaSoundSource>(Builder->BuildNewMetaSound(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSource::StaticClass(), "SubsonicContainerTestSource")).GetObject());
		}

		// A MetaSound Patch a patch builder builds that declares UE.Source and the Mono output format, so Play Source's
		// MetaSound kind takes it, though a Generator Source cannot play it yet. Named as MakeSourceMetaSound names its
		// MetaSound.
		UMetaSoundPatch* MakeSourcePatch()
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			UMetaSoundPatchBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatchBuilder::StaticClass(), "SubsonicContainerTestPatchBuilder"), Result);
			if (!Builder)
			{
				return nullptr;
			}

			Builder->AddInterface(Metasound::Frontend::SourceInterface::GetVersion().Name, Result);
			Builder->AddInterface(Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name, Result);
			return Cast<UMetaSoundPatch>(Builder->BuildNewMetaSound(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatch::StaticClass(), "SubsonicContainerTestPatch")).GetObject());
		}

		// The parameters of Action's play context, which Play Source and Play Sound both hold at "Context.SourceParameters".
		FGeneratorSourceParameterStore* FindSourceParameters(TInstancedStruct<Core::FSubsonicEventActionBase>& Action)
		{
			const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), Action.GetScriptStruct(), "Context.SourceParameters");
			const FStructProperty* StoreProperty = CastField<FStructProperty>(Resolved.Property);
			return StoreProperty && StoreProperty->Struct == FGeneratorSourceParameterStore::StaticStruct() ? static_cast<FGeneratorSourceParameterStore*>(const_cast<void*>(Resolved.ValueAddress)) : nullptr;
		}

		// Adds to Parameters the parameter Sound offers under ParameterName, as the editor's menu adds it. False when Sound
		// offers none of that name.
		bool AddOfferedParameter(FGeneratorSourceParameterStore& Parameters, const USoundBase& Sound, const FName ParameterName)
		{
			for (const TPair<FName, TArray<FAvailableSourceParameter>>& Group : Parameters.GetAvailableParameters(&Sound))
			{
				for (const FAvailableSourceParameter& Offered : Group.Value)
				{
					if (Offered.Info.ParameterName == ParameterName)
					{
						return Parameters.AddParameter(ParameterName, Offered.Info, Offered.BagDesc, Offered.InitValue);
					}
				}
			}
			return false;
		}

		// The key of a message, or of the pattern a formatted message was made from, which has none of its own: the last
		// format data, since GetHistoricFormatData lists the formats of its arguments first.
		FString GetMessageKey(const FText& Message)
		{
			TArray<FHistoricTextFormatData> FormatData;
			FTextInspector::GetHistoricFormatData(Message, FormatData);
			const FText Source = FormatData.IsEmpty() ? Message : FormatData.Last().SourceFmt.GetSourceText();
			return FTextInspector::GetKey(Source).Get(FString());
		}

		// Keys rather than messages, so the checks survive rewording.
		TArray<FString> ValidateAction(const TInstancedStruct<Core::FSubsonicEventActionBase>& Action)
		{
			const Core::FSubsonicEventCollectionDefinition Definition;
			Core::FSubsonicEvent OwningEvent;
			TArray<Core::Validation::FSubsonicDataValidationContext> Findings;
			Action.Get().IsDataValid(Definition, OwningEvent, 0, Findings);

			TArray<FString> Keys;
			for (const Core::Validation::FSubsonicDataValidationContext& Finding : Findings)
			{
				Keys.Add(GetMessageKey(Finding.Message));
			}
			return Keys;
		}
#endif // WITH_EDITOR

#if WITH_EDITOR
		// An engine wave with sound in it, at least MinSeconds long and not looping, for a sound to play and time; null when
		// the engine has none.
		USoundWave* FindTimedWave(float MinSeconds)
		{
			for (const TCHAR* Path : { TEXT("/Engine/EngineSounds/WhiteNoise.WhiteNoise"), TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing") })
			{
				USoundWave* Wave = LoadObject<USoundWave>(nullptr, Path);
				if (Wave && !Wave->IsLooping() && Wave->GetDuration() >= MinSeconds && Wave->GetDuration() < INDEFINITELY_LOOPING_DURATION)
				{
					return Wave;
				}
			}
			return nullptr;
		}

		// The sound a test's play started under HandleName on Host's executor, while it plays.
		TSharedPtr<FSubsonicActiveSoundInstance> FindPlayingSound(FExecutorHost& Host, const FName HandleName)
		{
			const Core::FExecutorScopeKey Key(Host.GetExecutor()->GetExecutor());
			USubsonicActiveSoundDataStore* DataStore = FindDeviceSubsystem<USubsonicActiveSoundDataStore>(Key);
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = DataStore ? DataStore->FindActiveSound(Key, HandleName) : nullptr;
			return Sound && Sound->IsPlaying() ? Sound : nullptr;
		}

		// What the main device holds of the sound under AudioComponentID, read with the audio thread suspended, which runs the
		// device's commands, this query included, on the calling thread.
		struct FDeviceSound
		{
			int32 Num = 0;
			float VolumeMultiplier = 0.0f;
			float PitchMultiplier = 0.0f;
			bool bEnableLowPassFilter = false;
			float LowPassFilterFrequency = 0.0f;
			bool bIsFadingOut = false;
			float FaderVolume = 0.0f;
			EModulationRouting VolumeRouting = EModulationRouting::Inherit;
			float VolumeModulationValue = 0.0f;
		};

		FDeviceSound ReadDeviceSound(const uint64 AudioComponentID)
		{
			FAudioThreadSuspendContext AudioThreadSuspend;
			const TSharedRef<FDeviceSound> Read = MakeShared<FDeviceSound>();
			FAudioDeviceManager::Get()->GetMainAudioDeviceRaw()->SendCommandToActiveSounds(AudioComponentID, [Read](FActiveSound& ActiveSound)
			{
				++Read->Num;
				Read->VolumeMultiplier = ActiveSound.VolumeMultiplier;
				Read->PitchMultiplier = ActiveSound.GetPitch();
				Read->bEnableLowPassFilter = ActiveSound.bEnableLowPassFilter;
				Read->LowPassFilterFrequency = ActiveSound.LowPassFilterFrequency;
				Read->bIsFadingOut = ActiveSound.FadeOut != FActiveSound::EFadeOut::None;
				Read->FaderVolume = ActiveSound.ComponentVolumeFader.GetVolume();
				Read->VolumeRouting = ActiveSound.ModulationRouting.VolumeRouting;
				Read->VolumeModulationValue = ActiveSound.ModulationRouting.VolumeModulationDestination.Value;
			});
			return *Read;
		}

		// A collection whose event Core::PlayEventName holds one Play Sound under HandleName, playing a container of Wave in
		// Mode that Author sets values on, and AuthorAction, if set, the rest of the action. Its action is returned in
		// OutAction too.
		USubsonicEventCollection* MakePlaySoundCollection(const UScriptStruct& PlaySoundStruct, const FSoundContainerConsumer& Consumer, const FName HandleName, USoundWave& Wave,
			TInstancedStruct<FSoundContainerMode>&& Mode, TFunctionRef<void(FSoundContainer&)> Author, TInstancedStruct<Core::FSubsonicEventActionBase>& OutAction,
			const TFunction<void(TInstancedStruct<Core::FSubsonicEventActionBase>&)>& AuthorAction = nullptr)
		{
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddEvent(Core::PlayEventName);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = Core::PlayEventName });
			if (!ActionDefinition || !Consumer.Rules)
			{
				return nullptr;
			}

			OutAction.InitializeAsScriptStruct(&PlaySoundStruct);
			OutAction.GetMutable().SetAudioHandleName("Handle", HandleName);
			FSoundContainer* Sounds = FindContainer(OutAction, Consumer);
			if (!Sounds)
			{
				return nullptr;
			}

			Sounds->SoundData = { MakeEntry(&Wave) };
			Sounds->SetMode(MoveTemp(Mode), *Consumer.Rules);
			Author(*Sounds);
			if (AuthorAction)
			{
				AuthorAction(OutAction);
			}
			ActionDefinition->SetAction(OutAction);
			Definition.SyncAudioHandles();
			return Collection;
		}

		// The modulation routing a Play Sound action starts its sound with: its Modulation Routing modifier's, added when it
		// has none. The types are private to SubsonicEngine, and the property system sees each TInstancedStruct as the
		// FInstancedStruct it wraps.
		FSoundModulationDefaultRoutingSettings* FindModulationRouting(TInstancedStruct<Core::FSubsonicEventActionBase>& PlayAction)
		{
			const UScriptStruct* Struct = PlayAction.GetScriptStruct();
			const FProperty* ModifiersProperty = Struct ? Struct->FindPropertyByName("Modifiers") : nullptr;
			TArray<FInstancedStruct>* Modifiers = ModifiersProperty ? ModifiersProperty->ContainerPtrToValuePtr<TArray<FInstancedStruct>>(PlayAction.GetMutableMemory()) : nullptr;
			const UScriptStruct* RoutingStruct = FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.ActiveSoundPlayModifier_ModulationRouting"));
			if (!Modifiers || !RoutingStruct)
			{
				return nullptr;
			}

			FInstancedStruct* Modifier = Modifiers->FindByPredicate([RoutingStruct](const FInstancedStruct& Candidate)
			{
				return Candidate.GetScriptStruct() == RoutingStruct;
			});
			if (!Modifier)
			{
				Modifier = &Modifiers->AddDefaulted_GetRef();
				Modifier->InitializeAs(RoutingStruct);
			}

			const FProperty* RoutingProperty = RoutingStruct->FindPropertyByName("ModulationRouting");
			return RoutingProperty ? RoutingProperty->ContainerPtrToValuePtr<FSoundModulationDefaultRoutingSettings>(Modifier->GetMutableMemory()) : nullptr;
		}
#endif // WITH_EDITOR
	} // namespace SoundContainerTestPrivate

	TEST_CLASS_WITH_FLAGS(SubsonicSoundContainerTest, "Audio.Subsonic.Engine.SoundContainer",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		// A world, an executor and its collection that outlive a test method, for a test that waits on the engine's ticks.
		TUniquePtr<FActorTestSpawner> LatentSpawner;
		TUniquePtr<FExecutorHost> LatentHost;
		TStrongObjectPtr<USubsonicEventCollection> LatentCollection;

		AFTER_EACH()
		{
			LatentHost.Reset();
			LatentSpawner.Reset();
			LatentCollection.Reset();
		}

		TEST_METHOD(ABindingPathNamesTheLevelsAPlayingSoundTakes)
		{
			using namespace SoundContainer;
			using EHolder = FBoundLevels::EHolder;

			const FName ContainerPath("Context.Sound.Container");
			const auto Matches = [&ContainerPath](const TCHAR* Path, const EHolder Holder, const ELevels Levels, const bool bShared, const int32 EntryIndex)
			{
				const FBoundLevels Bound = FindBoundLevels(ContainerPath, FName(Path));
				return Bound.Holder == Holder && Bound.Levels == Levels && Bound.bShared == bShared && Bound.EntryIndex == EntryIndex;
			};

			// The container, and what holds levels, set all of them; a level sets itself, its entry's alone.
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container"), EHolder::Container, ELevels::All, false, INDEX_NONE)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.ContainerData"), EHolder::SharedValues, ELevels::All, false, INDEX_NONE)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.ContainerData.Volume"), EHolder::Level, ELevels::Volume, true, INDEX_NONE)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.SoundData"), EHolder::Entries, ELevels::All, false, INDEX_NONE)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.SoundData[12]"), EHolder::Entry, ELevels::All, false, 12)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.SoundData[2].EntryData"), EHolder::EntryValues, ELevels::All, false, 2)));
			ASSERT_THAT(IsTrue(Matches(TEXT("Context.Sound.Container.SoundData[2].EntryData.HighpassCutoff"), EHolder::Level, ELevels::HighpassCutoff, false, 2)));

			// A time, a wave, a mode and a path outside the container set none.
			const TCHAR* NoLevelPaths[] =
			{
				TEXT("Context.Sound.Container.SoundData[2].EntryData.StartTime"),
				TEXT("Context.Sound.Container.SoundData[2].SoundWave"),
				TEXT("Context.Sound.Container.SoundData[x]"),
				TEXT("Context.Sound.Container.PlaybackMode"),
				TEXT("Context.Sound.ContainerAlike.ContainerData.Volume"),
				TEXT("Context.SourceParameters.Parameters.Volume")
			};
			for (const TCHAR* Path : NoLevelPaths)
			{
				ASSERT_THAT(IsTrue(FindBoundLevels(ContainerPath, FName(Path)).Holder == EHolder::None));
			}

			// Each holder sets the shared values or an entry's as far as it reaches.
			ASSERT_THAT(IsTrue(FindBoundLevels(ContainerPath, "Context.Sound.Container").SetsShared() && FindBoundLevels(ContainerPath, "Context.Sound.Container").SetsEntry(5)));
			ASSERT_THAT(IsFalse(FindBoundLevels(ContainerPath, "Context.Sound.Container.SoundData[1]").SetsShared()));
			ASSERT_THAT(IsFalse(FindBoundLevels(ContainerPath, "Context.Sound.Container.SoundData[1]").SetsEntry(2)));
			ASSERT_THAT(IsTrue(FindBoundLevels(ContainerPath, "Context.Sound.Container.SoundData").SetsEntry(2)));

			// The key an observing action keeps carries all of it back.
			FLiveValueKey Key;
			Key.Value = FLiveValueKey::EValue::Levels;
			Key.Levels = FindBoundLevels(ContainerPath, "Context.Sound.Container.SoundData[300].EntryData.PitchShift");
			const FLiveValueKey Unpacked = FLiveValueKey::Unpack(Key.Pack());
			ASSERT_THAT(IsTrue(Unpacked.Value == FLiveValueKey::EValue::Levels));
			ASSERT_THAT(IsTrue(Unpacked.Levels.Holder == EHolder::Level && Unpacked.Levels.Levels == ELevels::PitchShift));
			ASSERT_THAT(IsTrue(!Unpacked.Levels.bShared && Unpacked.Levels.EntryIndex == 300));
			ASSERT_THAT(IsTrue(FLiveValueKey::Unpack(FLiveValueKey{ .Value = FLiveValueKey::EValue::Routing }.Pack()).Levels.EntryIndex == INDEX_NONE));

			// A parameter store's paths: the store, its bag and a parameter, but not a sibling that shares its prefix.
			const FName StorePath("Context.SourceParameters");
			ASSERT_THAT(IsTrue(IsInParameterStore(StorePath, "Context.SourceParameters")));
			ASSERT_THAT(IsTrue(IsInParameterStore(StorePath, "Context.SourceParameters.Parameters.Frequency")));
			ASSERT_THAT(IsFalse(IsInParameterStore(StorePath, "Context.SourceParametersAlike")));
		}

		TEST_METHOD(AStoreKeepsOnlyTheParametersTheChangedBindingsSet)
		{
			using namespace SoundContainer;

			const FName StorePath("Context.SourceParameters");
			const auto MakeStore = []()
			{
				FGeneratorSourceParameterStore Store;
				for (const TCHAR* Name : { TEXT("Frequency"), TEXT("Gain"), TEXT("Shape") })
				{
					Store.GetParameters().AddProperty(Name, EPropertyBagPropertyType::Float);
				}
				return Store;
			};
			const auto CountParameters = [](const FGeneratorSourceParameterStore& Store)
			{
				const UPropertyBag* BagStruct = Store.GetConstParameters().GetPropertyBagStruct();
				return BagStruct ? BagStruct->GetPropertyDescs().Num() : 0;
			};
			const auto MakeChange = [](const TCHAR* Path)
			{
				return Core::FObservedBindingChange{ .ParameterName = "Bound", .PropertyPath = FName(Path) };
			};

			// A binding on one parameter, or on a value inside one, keeps that parameter.
			FSubsonicResolveTestAction Action;
			FGeneratorSourceParameterStore One = MakeStore();
			const Core::FObservedBindingChange OneChanges[] =
			{
				MakeChange(TEXT("Context.SourceParameters.Parameters.Gain")),
				MakeChange(TEXT("Context.SourceParameters.Parameters.Shape.Inner")),
				MakeChange(TEXT("Context.Sound.Container"))
			};
			KeepChangedParameters(Action, One, StorePath, OneChanges);
			ASSERT_THAT(AreEqual(2, CountParameters(One)));
			ASSERT_THAT(IsTrue(One.HasParameter("Gain") && One.HasParameter("Shape")));

			// A binding on the store, or on its bag, keeps each parameter that has no binding of its own, as a value an event
			// passes keeps what it passed.
			Action.AddPropertyBinding("EventGain", "Context.SourceParameters.Parameters.Gain");
			for (const TCHAR* WholePath : { TEXT("Context.SourceParameters"), TEXT("Context.SourceParameters.Parameters") })
			{
				FGeneratorSourceParameterStore Whole = MakeStore();
				const Core::FObservedBindingChange WholeChange = MakeChange(WholePath);
				KeepChangedParameters(Action, Whole, StorePath, MakeArrayView(&WholeChange, 1));
				ASSERT_THAT(AreEqual(2, CountParameters(Whole)));
				ASSERT_THAT(IsFalse(Whole.HasParameter("Gain")));
			}
		}

		TEST_METHOD(APlayFollowsOnlyTheBindingsThatChangedAndKeepsWhatItsEventPassed)
		{
			using namespace SoundContainer;
			using namespace SoundContainerTestPrivate;
			using EHolder = FBoundLevels::EHolder;

			// The executor's RPM, and a bank: a container whose shared pitch is 7, randomized within 0.5, and whose one entry plays
			// the wave the play plays with a pitch of 3 and a level of -1.
			USoundWave* Wave = MakeWave();
			FSoundContainer Bank;
			Bank.SoundData = { MakeEntry(Wave) };
			Bank.ContainerData.GetMutable<FSoundContainerPlaybackData>().PitchShift = 7.0f;
			Bank.ContainerData.GetMutable<FSoundContainerPlaybackData>().PitchShiftRandomOffset = 0.5f;
			FSoundContainerEntryPlaybackData& BankEntry = Bank.SoundData[0].EntryData.GetMutable<FSoundContainerEntryPlaybackData>();
			BankEntry.PitchShift = 3.0f;
			BankEntry.Volume = -1.0f;
			FSubsonicParameterStore Store;
			Store.GetParameters().AddProperty("RPM", EPropertyBagPropertyType::Float);
			Store.GetParameters().SetValueFloat("RPM", 12.0f);
			Store.GetParameters().AddProperty("Bank", EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
			ASSERT_THAT(IsTrue(Store.GetParameters().SetValueStruct("Bank", FConstStructView::Make(Bank)) == EPropertyBagResult::Success));

			// The action binds its shared pitch to RPM, its container to the bank, and its entry's level to an event's Surface,
			// which the context, the executor's and the collection's levels, does not hold.
			FSubsonicResolveTestAction Action;
			Action.Sounds.SoundData = { MakeEntry(Wave) };
			Action.AddPropertyBinding("RPM", "Sounds.ContainerData.PitchShift");
			Action.AddPropertyBinding("Bank", "Sounds");
			Action.AddPropertyBinding("Surface", "Sounds.SoundData[0].EntryData.Volume");
			Core::FExecutorContext Context;
			Context.ParameterStores.Add(&Store);
			Context.ActionScriptStruct = FSubsonicResolveTestAction::StaticStruct();

			// The play resolved its entry's level from its event, -6, and picked a random amount for its shared pitch.
			FSoundContainerPlay Play{ .ActionId = &Action, .EntryIndex = 0, .bStacksEntryLevels = true };
			Play.Entry.Volume = -6.0f;
			Play.Shared.PitchShiftRandomOffset = 2.0f;
			Play.SharedDeltas.PitchShift = 1.5f;

			// RPM changes: only the shared pitch moves, by its own binding, with no container read and the play's amount kept.
			int32 NumResolves = 0;
			const auto ResolveSounds = [&Action, &Context, &NumResolves]()
			{
				++NumResolves;
				return Action.ResolveSounds(Context);
			};
			{
				FPlayLevelUpdater Updater(Action, "Sounds", Context, ResolveSounds);
				const Core::FObservedBindingChange Change{ .ParameterName = "RPM", .PropertyPath = "Sounds.ContainerData.PitchShift" };
				Updater.Add(Change, FindBoundLevels("Sounds", Change.PropertyPath));
				ELevels SharedMoved = ELevels::None;
				ELevels EntryMoved = ELevels::None;
				Updater.Update(Play, *Wave, SharedMoved, EntryMoved);
				ASSERT_THAT(IsTrue(SharedMoved == ELevels::PitchShift && EntryMoved == ELevels::None));
				ASSERT_THAT(IsNear(12.0f, Play.Shared.PitchShift, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsNear(13.5f, UE::SoundContainer::ApplyRandomDeltas(Play.Shared, Play.SharedDeltas).PitchShift, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsNear(-6.0f, Play.Entry.Volume, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(AreEqual(0, NumResolves));
			}

			// The bank changes: it supplies each level no nearer binding sets, the entry's pitch, but not the shared pitch RPM
			// sets, nor the entry's level the event passed.
			{
				FPlayLevelUpdater Updater(Action, "Sounds", Context, ResolveSounds);
				const Core::FObservedBindingChange Change{ .ParameterName = "Bank", .PropertyPath = "Sounds" };
				const FBoundLevels Bound = FindBoundLevels("Sounds", Change.PropertyPath);
				ASSERT_THAT(IsTrue(Bound.Holder == EHolder::Container));
				Updater.Add(Change, Bound);
				ELevels SharedMoved = ELevels::None;
				ELevels EntryMoved = ELevels::None;
				Updater.Update(Play, *Wave, SharedMoved, EntryMoved);
				ASSERT_THAT(IsNear(12.0f, Play.Shared.PitchShift, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsNear(3.0f, Play.Entry.PitchShift, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsNear(-6.0f, Play.Entry.Volume, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsTrue(EnumHasAnyFlags(EntryMoved, ELevels::PitchShift) && !EnumHasAnyFlags(EntryMoved, ELevels::Volume)));
				ASSERT_THAT(AreEqual(1, NumResolves));

				// The bank still supplies the shared pitch's random offset, which takes no binding, so the play's amount is
				// held within the bank's 0.5 around RPM's value.
				ASSERT_THAT(IsNear(0.5f, Play.Shared.PitchShiftRandomOffset, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsTrue(EnumHasAnyFlags(SharedMoved, ELevels::PitchShift)));
				ASSERT_THAT(IsNear(12.5f, UE::SoundContainer::ApplyRandomDeltas(Play.Shared, Play.SharedDeltas).PitchShift, UE_KINDA_SMALL_NUMBER));

				// A play of another wave, as after the bank replaced the entry's wave, keeps its entry's values.
				FSoundContainerPlay OtherPlay{ .ActionId = &Action, .EntryIndex = 0, .bStacksEntryLevels = true };
				ELevels OtherEntryMoved = ELevels::None;
				Updater.Update(OtherPlay, *MakeWave(), SharedMoved, OtherEntryMoved);
				ASSERT_THAT(IsTrue(OtherEntryMoved == ELevels::None));
				ASSERT_THAT(AreEqual(1, NumResolves));
			}

			// A binding on the entry's wave sits nearer than the bank, so the bank doesn't supply the wave, and the bank's entry
			// values reach a play of whatever wave that binding supplied.
			{
				const FName SoundPath = MakeWavePropertyPath("Sounds", 0);
				Action.AddPropertyBinding("Supplied", SoundPath);
				FPlayLevelUpdater Updater(Action, "Sounds", Context, ResolveSounds);
				const Core::FObservedBindingChange Change{ .ParameterName = "Bank", .PropertyPath = "Sounds" };
				Updater.Add(Change, FindBoundLevels("Sounds", Change.PropertyPath));
				FSoundContainerPlay SuppliedPlay{ .ActionId = &Action, .EntryIndex = 0, .bStacksEntryLevels = true };
				ELevels SharedMoved = ELevels::None;
				ELevels SuppliedEntryMoved = ELevels::None;
				Updater.Update(SuppliedPlay, *MakeWave(), SharedMoved, SuppliedEntryMoved);
				Action.RemovePropertyBinding(SoundPath);
				ASSERT_THAT(IsTrue(EnumHasAnyFlags(SuppliedEntryMoved, ELevels::PitchShift)));
				ASSERT_THAT(IsNear(3.0f, SuppliedPlay.Entry.PitchShift, UE_KINDA_SMALL_NUMBER));
			}
		}

		TEST_METHOD(BuiltInStoreTakesTheSharedLevelsAndTheEntrysWindow)
		{
			FSoundContainerPlaybackData Shared;
			Shared.Volume = -6.0f;
			Shared.PitchShift = 7.0f;
			Shared.LowpassCutoff = 8000.0f;
			Shared.HighpassCutoff = 120.0f;

			// The entry's own level, pitch and cutoffs are the consumer's to stack, so none of them reaches the store.
			FSoundContainerEntryPlaybackData Entry;
			Entry.Volume = -30.0f;
			Entry.PitchShift = -12.0f;
			Entry.LowpassCutoff = 50.0f;
			Entry.HighpassCutoff = 15000.0f;
			Entry.StartTime = 0.125f;
			Entry.StopTime = 2.5f;
			Entry.AttackTime = 0.25f;
			Entry.DecayTime = 0.75f;
			Entry.ReleaseTime = 1.5f;

			// Distinct values, so a field written under another's name fails.
			const TPair<FName, float> Expected[] =
			{
				{ BuiltInParameters::Volume, -6.0f },
				{ BuiltInParameters::PitchShift, 7.0f },
				{ BuiltInParameters::LowpassCutoff, 8000.0f },
				{ BuiltInParameters::HighpassCutoff, 120.0f },
				{ BuiltInParameters::StartTime, 0.125f },
				{ BuiltInParameters::StopTime, 2.5f },
				{ BuiltInParameters::AttackTime, 0.25f },
				{ BuiltInParameters::DecayTime, 0.75f },
				{ BuiltInParameters::ReleaseTime, 1.5f }
			};

			const FGeneratorSourceParameterStore Store = SoundContainer::MakeBuiltInParameterStore(Shared, Entry);
			ASSERT_THAT(AreEqual(static_cast<int32>(UE_ARRAY_COUNT(Expected)), Store.Parameters.GetNumPropertiesInBag()));

			for (const TPair<FName, float>& Value : Expected)
			{
				const FPropertyBagPropertyDesc* Desc = Store.Parameters.FindPropertyDescByName(Value.Key);
				ASSERT_THAT(IsNotNull(Desc));
				ASSERT_THAT(IsTrue(Desc->ValueType == EPropertyBagPropertyType::Float));

				const TValueOrError<float, EPropertyBagResult> Stored = Store.Parameters.GetValueFloat(Value.Key);
				ASSERT_THAT(IsTrue(Stored.HasValue()));
				ASSERT_THAT(IsNear(Value.Value, Stored.GetValue(), UE_KINDA_SMALL_NUMBER));
			}
		}

		TEST_METHOD(ContainersAreFoundInsideAnActionAndGatheredWhenTheyLoadWithTheCollection)
		{
			const FSoftObjectPath FirstPath(TEXT("/Game/SubsonicTest/First.First"));
			const FSoftObjectPath SecondPath(TEXT("/Game/SubsonicTest/Second.Second"));

			TInstancedStruct<Core::FSubsonicEventActionBase> Action = TInstancedStruct<Core::FSubsonicEventActionBase>::Make<FSubsonicEventAction_GeneratorSourcePlay>();
			FSoundContainer& Sounds = *Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.FindMutableSounds();
			Sounds.SoundData.SetNum(3);
			Sounds.SoundData[0].SoundWave = TSoftObjectPtr<USoundWave>(FirstPath);
			Sounds.SoundData[2].SoundWave = TSoftObjectPtr<USoundWave>(SecondPath);

			// The container sits inside the action's Context, and the walk finds it there.
			TArray<const FSoundContainer*> Found;
			UE::SoundContainer::ForEachContainer(*Action.GetScriptStruct(), Action.GetMemory(), [&Found](const FSoundContainer& Container)
			{
				Found.Add(&Container);
			});
			ASSERT_THAT(AreEqual(1, Found.Num()));
			ASSERT_THAT(IsTrue(Found[0] == &Sounds));

#if WITH_EDITOR
			// Gathering visits the collection's events, and takes each wave once, leaving out the empty entry.
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "GatherTest";
			Definition.AddEvent(EventName);
			const Core::FEventHandle EventHandle = { .Collection = Collection->GetHandle(), .EventName = EventName };
			for (int32 Copy = 0; Copy < 2; ++Copy)
			{
				if (Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle))
				{
					ActionDefinition->SetAction(Action);
				}
			}

			TArray<FSoftObjectPath> Paths;
			SoundContainer::GatherWavesToLoadWithParent(Definition, Paths);
			ASSERT_THAT(AreEqual(2, Paths.Num()));
			ASSERT_THAT(IsTrue(Paths.Contains(FirstPath) && Paths.Contains(SecondPath)));

			// A container that loads on selection asks for nothing up front.
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			ASSERT_THAT(IsNotNull(Event));
			for (Core::FSubsonicEventActionDefinition& ActionDefinition : Event->GetMutableActionCollection())
			{
				static_cast<FSubsonicEventAction_GeneratorSourcePlay*>(ActionDefinition.GetMutableActionBase())->Context.FindMutableSounds()->LoadBehavior = ESoundContainerLoadBehavior::OnExecution;
			}
			Paths.Reset();
			SoundContainer::GatherWavesToLoadWithParent(Definition, Paths);
			ASSERT_THAT(AreEqual(0, Paths.Num()));

			// Nor does one on a disabled action, which never runs.
			for (Core::FSubsonicEventActionDefinition& ActionDefinition : Event->GetMutableActionCollection())
			{
				static_cast<FSubsonicEventAction_GeneratorSourcePlay*>(ActionDefinition.GetMutableActionBase())->Context.FindMutableSounds()->LoadBehavior = ESoundContainerLoadBehavior::WithParent;
				ActionDefinition.SetEnabled(false);
			}
			Paths.Reset();
			SoundContainer::GatherWavesToLoadWithParent(Definition, Paths);
			ASSERT_THAT(AreEqual(0, Paths.Num()));
#endif // WITH_EDITOR
		}

		TEST_METHOD(AnObjectParameterDrivesASoftWaveButASoftOneNeverDrivesAnObject)
		{
			using namespace SoundContainerTestPrivate;
			using namespace Core::BindingUtils;

			const FName ObjectName = "ObjectWave";
			const FName SoftName = "SoftWave";
			FInstancedPropertyBag Bag;
			Bag.AddProperty(ObjectName, EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Bag.AddProperty(SoftName, EPropertyBagPropertyType::SoftObject, USoundWave::StaticClass());

			USoundWave* Wave = MakeWave();
			ASSERT_THAT(IsTrue(Bag.SetValueObject(ObjectName, Wave) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Bag.SetValueSoftPath(SoftName, Wave) == EPropertyBagResult::Success));

			const FProperty* ObjectParameter = Bag.FindPropertyDescByName(ObjectName)->CachedProperty;
			const FProperty* SoftParameter = Bag.FindPropertyDescByName(SoftName)->CachedProperty;
			const void* BagMemory = Bag.GetValue().GetMemory();

			// An object member to drive, standing in for an action's.
			const FName TargetName = "TargetWave";
			FInstancedPropertyBag Targets;
			Targets.AddProperty(TargetName, EPropertyBagPropertyType::Object, USoundWave::StaticClass());

			const FProperty* SoftTarget = FSoundContainerEntry::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave));
			const FProperty* ObjectTarget = Targets.FindPropertyDescByName(TargetName)->CachedProperty;
			ASSERT_THAT(IsTrue(SoftTarget && SoftTarget->IsA<FSoftObjectProperty>()));
			ASSERT_THAT(IsTrue(ObjectTarget && ObjectTarget->IsA<FObjectProperty>()));

			// The asserts return on a null target, which static analysis cannot see through IsTrue.
			CA_ASSUME(SoftTarget && ObjectTarget);

			// An object parameter stores its object's path in a soft wave.
			ASSERT_THAT(IsTrue(ArePropertiesBindingCompatible(ObjectParameter, SoftTarget)));
			FSoundContainerEntry FromObject;
			ASSERT_THAT(IsTrue(CopyCompatibleValue(ObjectParameter, ObjectParameter->ContainerPtrToValuePtr<void>(BagMemory), SoftTarget, SoftTarget->ContainerPtrToValuePtr<void>(&FromObject))));
			ASSERT_THAT(IsTrue(FromObject.SoundWave.Get() == Wave));

			// A soft parameter copies into a soft wave as it is.
			ASSERT_THAT(IsTrue(ArePropertiesBindingCompatible(SoftParameter, SoftTarget)));
			FSoundContainerEntry FromSoft;
			ASSERT_THAT(IsTrue(CopyCompatibleValue(SoftParameter, SoftParameter->ContainerPtrToValuePtr<void>(BagMemory), SoftTarget, SoftTarget->ContainerPtrToValuePtr<void>(&FromSoft))));
			ASSERT_THAT(IsTrue(FromSoft.SoundWave.ToSoftObjectPath() == FSoftObjectPath(Wave)));

			// A soft parameter would need a load to drive an object, so it never binds to one, and copies nothing.
			ASSERT_THAT(IsFalse(ArePropertiesBindingCompatible(SoftParameter, ObjectTarget)));
			void* TargetMemory = Targets.GetMutableValue().GetMemory();
			ASSERT_THAT(IsFalse(CopyCompatibleValue(SoftParameter, SoftParameter->ContainerPtrToValuePtr<void>(BagMemory), ObjectTarget, ObjectTarget->ContainerPtrToValuePtr<void>(TargetMemory))));
			const TValueOrError<UObject*, EPropertyBagResult> Untouched = Targets.GetValueObject(TargetName);
			ASSERT_THAT(IsTrue(Untouched.HasValue() && Untouched.GetValue() == nullptr));

			// An object parameter still drives an object target.
			ASSERT_THAT(IsTrue(ArePropertiesBindingCompatible(ObjectParameter, ObjectTarget)));
		}

#if WITH_EDITOR
		TEST_METHOD(PlaySoundPlaysWhatPlaySourcePlaysUnderItsOwnRules)
		{
			using namespace SoundContainerTestPrivate;

			// Play Sound's container is Context.Sound.Container, and the MetaSound it can play in its place Context.Sound.MetaSound.
			// Its rules apply the window's end and the fade out, which a timer times, but leave out the release, which Play
			// Source applies.
			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);
			ASSERT_THAT(AreEqual(FName("Context.Sound.Container"), Consumer->ContainerPath));
			ASSERT_THAT(AreEqual(FName("Context.Sound.MetaSound"), Consumer->MetaSoundPath));
			ASSERT_THAT(IsTrue(Consumer->Rules->bAppliesWindowEnd));
			ASSERT_THAT(IsTrue(Consumer->Rules->bAppliesFadeOut));
			ASSERT_THAT(IsFalse(Consumer->Rules->bAppliesRelease));
			const FSoundContainerConsumer* PlaySourceConsumer = SoundContainer::FindConsumer(*FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			ASSERT_THAT(IsTrue(PlaySourceConsumer && PlaySourceConsumer->Rules && PlaySourceConsumer->Rules->bAppliesWindowEnd && PlaySourceConsumer->Rules->bAppliesFadeOut
				&& PlaySourceConsumer->Rules->bAppliesRelease));

			// A new action holds Single mode's one empty entry, with the playback values it reads.
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(PlaySoundStruct);
			FSoundContainer* Sounds = FindContainer(Action, *Consumer);
			ASSERT_THAT(IsNotNull(Sounds));
			CA_ASSUME(Sounds);
			ASSERT_THAT(IsTrue(Sounds->IsMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(AreEqual(1, Sounds->SoundData.Num()));
			ASSERT_THAT(IsNotNull(Sounds->ContainerData.GetPtr<FSoundContainerPlaybackData>()));
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_NoSound") }, ValidateAction(Action)));

			// The container plays an exact SoundWave, and no wave of another class, which C++ or a binding's default can set: a
			// MetaSound Source, which plays from the MetaSound kind, a bare procedural wave or a source bus.
			Sounds->SoundData = { MakeEntry(MakeWave()) };
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));
			USoundWave* const RefusedWaves[] = { NewObject<UMetaSoundSource>(GetTransientPackage()), NewObject<USoundWaveProcedural>(GetTransientPackage()), NewObject<USoundSourceBus>(GetTransientPackage()) };
			for (USoundWave* RefusedWave : RefusedWaves)
			{
				Sounds->SoundData = { MakeEntry(RefusedWave) };
				ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_RefusedWave") }, ValidateAction(Action)));
			}

			// A selector conformed to its mode empties each such entry, as Play Source's does.
			Sounds->SoundData = { MakeEntry(NewObject<UMetaSoundSource>(GetTransientPackage())), MakeEntry(MakeWave()), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())) };
			Sounds->SetMode(MakeMode<FSoundContainerMode_Shuffle>(), *Consumer->Rules);
			ASSERT_THAT(AreEqual(3, Sounds->SoundData.Num()));
			ASSERT_THAT(IsTrue(Sounds->SoundData[0].SoundWave.IsNull()));
			ASSERT_THAT(IsFalse(Sounds->SoundData[1].SoundWave.IsNull()));
			ASSERT_THAT(IsTrue(Sounds->SoundData[2].SoundWave.IsNull()));
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_EmptyEntries") }, ValidateAction(Action)));

			// An entry whose wave a binding supplies is the play's to judge.
			Sounds->SoundData = { FSoundContainerEntry() };
			Action.GetMutable().AddPropertyBinding("Wave", SoundContainer::MakeWavePropertyPath(Consumer->ContainerPath, 0));
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));
		}

		TEST_METHOD(GatheringTakesPlaySoundsSoftMetaSoundButNotPlaySourcesHardOne)
		{
			using namespace SoundContainerTestPrivate;

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsNotNull(Consumer));
			CA_ASSUME(Consumer);

			// Play Sound's MetaSound kind holds a soft reference, which has no load behavior and loads with the executor, so
			// a play never waits on it.
			const FSoftObjectPath MetaSoundPath(TEXT("/Game/SubsonicTest/MetaSound.MetaSound"));
			TInstancedStruct<Core::FSubsonicEventActionBase> PlaySound;
			PlaySound.InitializeAsScriptStruct(PlaySoundStruct);
			ASSERT_THAT(IsTrue(SetPlaySoundMetaSound(PlaySound, *Consumer, MetaSoundPath)));
			ASSERT_THAT(IsNull(FindContainer(PlaySound, *Consumer)));

			// Play Source's holds a hard reference, which loads with the collection, so there is nothing to gather.
			TInstancedStruct<Core::FSubsonicEventActionBase> PlaySource = TInstancedStruct<Core::FSubsonicEventActionBase>::Make<FSubsonicEventAction_GeneratorSourcePlay>();
			FGeneratorSourcePlaySound_MetaSound& PlaySourceKind = PlaySource.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.Sound.InitializeAs<FGeneratorSourcePlaySound_MetaSound>();
			PlaySourceKind.MetaSound = TScriptInterface<IMetaSoundDocumentInterface>(NewObject<UMetaSoundSource>(GetTransientPackage()));

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "GatherTest";
			Definition.AddEvent(EventName);
			const Core::FEventHandle EventHandle = { .Collection = Collection->GetHandle(), .EventName = EventName };
			for (const TInstancedStruct<Core::FSubsonicEventActionBase>* Action : { &PlaySound, &PlaySource })
			{
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle);
				ASSERT_THAT(IsNotNull(ActionDefinition));
				CA_ASSUME(ActionDefinition);
				ActionDefinition->SetAction(*Action);
			}

			TArray<FSoftObjectPath> Paths;
			SoundContainer::GatherWavesToLoadWithParent(Definition, Paths);
			ASSERT_THAT(AreEqual(1, Paths.Num()));
			ASSERT_THAT(IsTrue(Paths[0] == MetaSoundPath));

			// A disabled action never runs, so its MetaSound is not asked for either.
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			ASSERT_THAT(IsNotNull(Event));
			CA_ASSUME(Event);
			Event->GetMutableActionCollection()[0].SetEnabled(false);
			Paths.Reset();
			SoundContainer::GatherWavesToLoadWithParent(Definition, Paths);
			ASSERT_THAT(AreEqual(0, Paths.Num()));
		}

		TEST_METHOD(PruningKeepsTheParametersOfAMetaSoundThatIsSetButGivesNoSound)
		{
			using namespace SoundContainerTestPrivate;

			// A MetaSound Source with a Float input, Gain, which it offers as a parameter once its resources are set up.
			const FName GainName = "Gain";
			UMetaSoundSource* MetaSound = MakeSourceMetaSound(GainName);
			ASSERT_THAT(IsNotNull(MetaSound));
			CA_ASSUME(MetaSound);
			MetaSound->InitResources();

			// A MetaSound each action holds that gives no sound: Play Source's patch, which a Generator Source cannot play yet,
			// and Play Sound's soft reference to an asset that is no MetaSound Source, as a path an asset of another class
			// took over leaves it.
			UMetaSoundPatch* Patch = MakeSourcePatch();
			ASSERT_THAT(IsNotNull(Patch));
			const FSoftObjectPath WavePath(TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing"));
			ASSERT_THAT(IsNotNull(Cast<USoundWave>(WavePath.TryLoad())));

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const UScriptStruct* const ActionStructs[] = { FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), PlaySoundStruct };
			for (const UScriptStruct* ActionStruct : ActionStructs)
			{
				const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*ActionStruct);
				ASSERT_THAT(IsTrue(Consumer && Consumer->RemoveStaleParameters && Consumer->SwitchToMetaSound));
				CA_ASSUME(Consumer);
				TInstancedStruct<Core::FSubsonicEventActionBase> Action;
				Action.InitializeAsScriptStruct(ActionStruct);
				FGeneratorSourceParameterStore* Parameters = FindSourceParameters(Action);
				ASSERT_THAT(IsNotNull(Parameters));
				CA_ASSUME(Parameters);

				// The MetaSound is the action's sound, and Gain one of its parameters.
				ASSERT_THAT(IsTrue(Consumer->SwitchToMetaSound(Action.GetMutable(), MetaSound)));
				ASSERT_THAT(IsTrue(AddOfferedParameter(*Parameters, *MetaSound, GainName)));
				Consumer->RemoveStaleParameters(Action.GetMutable());
				ASSERT_THAT(IsTrue(Parameters->HasParameter(GainName)));

				// A MetaSound that is set but gives no sound lists no inputs to prune against, so Gain stays.
				if (ActionStruct == PlaySoundStruct)
				{
					ASSERT_THAT(IsTrue(SetPlaySoundMetaSound(Action, *Consumer, WavePath)));
				}
				else
				{
					ASSERT_THAT(IsTrue(Consumer->SwitchToMetaSound(Action.GetMutable(), Patch)));
				}
				Consumer->RemoveStaleParameters(Action.GetMutable());
				ASSERT_THAT(IsTrue(Parameters->HasParameter(GainName)));

				// With no MetaSound set, Gain goes.
				ASSERT_THAT(IsTrue(Consumer->SwitchToMetaSound(Action.GetMutable(), nullptr)));
				Consumer->RemoveStaleParameters(Action.GetMutable());
				ASSERT_THAT(IsFalse(Parameters->HasParameter(GainName)));
			}
		}

		TEST_METHOD(ValidatingTheSoundsReportsEachWarningAsAnActionConfigFinding)
		{
			using namespace SoundContainerTestPrivate;

			// A selector with an empty entry beside a wave: the container's own check warns of the empty entry.
			FSoundContainer Sounds;
			Sounds.SoundData = { MakeEntry(MakeWave()), FSoundContainerEntry() };
			Sounds.Mode = MakeMode<FSoundContainerMode_Random>();
			TArray<Core::Validation::FSubsonicDataValidationContext> Findings;
			SoundContainer::ValidateSounds(Sounds, [](int32) { return false; }, Findings);
			ASSERT_THAT(AreEqual(1, Findings.Num()));
			ASSERT_THAT(IsTrue(Findings[0].Severity == Core::Validation::ESeverity::Warning));
			ASSERT_THAT(AreEqual(FName("ActionConfig"), Findings[0].ProducerId));
			ASSERT_THAT(AreEqual(FString(TEXT("SoundContainer_EmptyEntries")), FTextInspector::GetKey(Findings[0].Message).Get(FString())));

			// Findings already there stay, and a container its check passes adds none.
			Sounds.SoundData = { MakeEntry(MakeWave()) };
			SoundContainer::ValidateSounds(Sounds, [](int32) { return false; }, Findings);
			ASSERT_THAT(AreEqual(1, Findings.Num()));
		}

		TEST_METHOD(ABindingOnTheWholeContainerLeavesNothingInsideItToBind)
		{
			using namespace SoundContainerTestPrivate;

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);
			const FName ContainerPath = Consumer->ContainerPath;

			// A selector of two waves.
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(PlaySoundStruct);
			FSoundContainer* Sounds = FindContainer(Action, *Consumer);
			ASSERT_THAT(IsNotNull(Sounds));
			CA_ASSUME(Sounds);
			Sounds->SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Sounds->SetMode(MakeMode<FSoundContainerMode_Random>(), *Consumer->Rules);

			// Unbound, any value in the container takes a binding.
			const FName WavePath = SoundContainer::MakeWavePropertyPath(ContainerPath, 1);
			const FName EntryPitchPath = *FString::Printf(TEXT("%s.SoundData[0].EntryData.PitchShift"), *ContainerPath.ToString());
			const FName SharedVolumePath = *FString::Printf(TEXT("%s.ContainerData.Volume"), *ContainerPath.ToString());
			const FName PlaybackModePath = *FString::Printf(TEXT("%s.PlaybackMode"), *ContainerPath.ToString());
			ASSERT_THAT(IsFalse(SoundContainer::IsContainerBound(Action.Get(), ContainerPath)));
			ASSERT_THAT(IsTrue(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, WavePath)));
			ASSERT_THAT(IsTrue(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, SharedVolumePath)));

			// Bindings on an entry's wave, on a value inside an entry and on a shared value are all inside the container.
			Core::FSubsonicEventActionBase& MutableAction = Action.GetMutable();
			MutableAction.AddPropertyBinding("Wave", WavePath);
			MutableAction.AddPropertyBinding("Pitch", EntryPitchPath);
			MutableAction.AddPropertyBinding("Level", SharedVolumePath);
			ASSERT_THAT(AreEqual(3, SoundContainer::FindBindingsInContainer(Action.Get(), ContainerPath).Num()));
			ASSERT_THAT(IsFalse(SoundContainer::RemoveBindingsUnderBoundContainer(MutableAction, ContainerPath)));
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));

			// Bound, the container's binding supplies everything in it, the shared values included, so only the binding itself
			// takes a binding, and none inside it applies.
			MutableAction.AddPropertyBinding("Sounds", ContainerPath);
			ASSERT_THAT(IsTrue(SoundContainer::IsContainerBound(Action.Get(), ContainerPath)));
			ASSERT_THAT(IsTrue(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, ContainerPath)));
			ASSERT_THAT(IsFalse(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, SharedVolumePath)));
			ASSERT_THAT(IsFalse(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, WavePath)));
			ASSERT_THAT(IsFalse(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, EntryPitchPath)));
			ASSERT_THAT(IsFalse(SoundContainer::CanBindInContainer(Action.Get(), ContainerPath, PlaybackModePath)));
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_BindingsUnderBoundContainer") }, ValidateAction(Action)));

			// Removing the bindings inside it leaves only the container's.
			ASSERT_THAT(IsTrue(SoundContainer::RemoveBindingsUnderBoundContainer(MutableAction, ContainerPath)));
			ASSERT_THAT(AreEqual(0, SoundContainer::FindBindingsInContainer(Action.Get(), ContainerPath).Num()));
			ASSERT_THAT(AreEqual(FName("Sounds"), Action.Get().GetBoundParameterForProperty(ContainerPath)));
			ASSERT_THAT(IsTrue(Action.Get().GetBoundParameterForProperty(SharedVolumePath).IsNone()));
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));
		}

		TEST_METHOD(ALoopLeavesOutTheStopAndDecayOfEveryEntry)
		{
			using namespace SoundContainerTestPrivate;

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);
			const FName ContainerPath = Consumer->ContainerPath;

			// A selector of two waves, playing once, with its second entry's start, stop and decay bound.
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(PlaySoundStruct);
			FSoundContainer* Sounds = FindContainer(Action, *Consumer);
			ASSERT_THAT(IsNotNull(Sounds));
			CA_ASSUME(Sounds);
			Sounds->SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Sounds->SetMode(MakeMode<FSoundContainerMode_Random>(), *Consumer->Rules);
			Sounds->PlaybackMode = ESoundContainerPlaybackMode::OneShot;

			const FName StartPath = *FString::Printf(TEXT("%s.SoundData[1].EntryData.StartTime"), *ContainerPath.ToString());
			const FName StopPath = *FString::Printf(TEXT("%s.SoundData[1].EntryData.StopTime"), *ContainerPath.ToString());
			const FName DecayPath = *FString::Printf(TEXT("%s.SoundData[1].EntryData.DecayTime"), *ContainerPath.ToString());
			Core::FSubsonicEventActionBase& MutableAction = Action.GetMutable();
			MutableAction.AddPropertyBinding("Begin", StartPath);
			MutableAction.AddPropertyBinding("End", StopPath);
			MutableAction.AddPropertyBinding("Fade", DecayPath);

			// Playing once, the stop and decay apply and keep their bindings.
			ASSERT_THAT(IsFalse(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, StopPath)));
			ASSERT_THAT(IsFalse(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, DecayPath)));
			ASSERT_THAT(IsFalse(SoundContainer::RemoveBindingsLeftOutByLoop(MutableAction, *Sounds, ContainerPath)));
			ASSERT_THAT(AreEqual(FName("End"), Action.Get().GetBoundParameterForProperty(StopPath)));
			ASSERT_THAT(AreEqual(FName("Fade"), Action.Get().GetBoundParameterForProperty(DecayPath)));

			// Looping, every entry's stop and decay take no binding, and their bindings go; the other values keep theirs.
			Sounds->PlaybackMode = ESoundContainerPlaybackMode::Loop;
			ASSERT_THAT(IsTrue(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, StopPath)));
			ASSERT_THAT(IsTrue(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, DecayPath)));
			ASSERT_THAT(IsTrue(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, *FString::Printf(TEXT("%s.SoundData[0].EntryData.DecayTime"), *ContainerPath.ToString()))));
			ASSERT_THAT(IsFalse(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, StartPath)));
			ASSERT_THAT(IsFalse(SoundContainer::IsBindingLeftOutByLoop(*Sounds, ContainerPath, *FString::Printf(TEXT("%s.ContainerData.Volume"), *ContainerPath.ToString()))));
			ASSERT_THAT(IsTrue(SoundContainer::RemoveBindingsLeftOutByLoop(MutableAction, *Sounds, ContainerPath)));
			ASSERT_THAT(IsTrue(Action.Get().GetBoundParameterForProperty(StopPath).IsNone()));
			ASSERT_THAT(IsTrue(Action.Get().GetBoundParameterForProperty(DecayPath).IsNone()));
			ASSERT_THAT(AreEqual(FName("Begin"), Action.Get().GetBoundParameterForProperty(StartPath)));
		}

		TEST_METHOD(ABindingOnAWaveHoldsItsEntrysValuesAtTheirDefaults)
		{
			using namespace SoundContainerTestPrivate;

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);
			const FName ContainerPath = Consumer->ContainerPath;

			// A selector of two waves, each with a window start of its own, and the second's level bound.
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			Action.InitializeAsScriptStruct(PlaySoundStruct);
			FSoundContainer* Sounds = FindContainer(Action, *Consumer);
			ASSERT_THAT(IsNotNull(Sounds));
			CA_ASSUME(Sounds);
			Sounds->SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Sounds->SetMode(MakeMode<FSoundContainerMode_Random>(), *Consumer->Rules);
			Sounds->Conform(*Consumer->Rules);
			FSoundContainerEntryPlaybackData* First = Sounds->SoundData[0].EntryData.GetMutablePtr<FSoundContainerEntryPlaybackData>();
			FSoundContainerEntryPlaybackData* Second = Sounds->SoundData[1].EntryData.GetMutablePtr<FSoundContainerEntryPlaybackData>();
			ASSERT_THAT(IsTrue(First && Second));
			CA_ASSUME(First && Second);
			First->StartTime = 0.5f;
			Second->StartTime = 0.25f;
			Second->Volume = -6.0f;
			Core::FSubsonicEventActionBase& MutableAction = Action.GetMutable();
			const FName SecondVolumePath = *FString::Printf(TEXT("%s.SoundData[1].EntryData.Volume"), *ContainerPath.ToString());
			MutableAction.AddPropertyBinding("Level", SecondVolumePath);

			// Unbound, the entry keeps its values and their bindings.
			ASSERT_THAT(AreEqual(TArray<FName>{ SecondVolumePath }, SoundContainer::FindEntryValueBindings(Action.Get(), ContainerPath, 1)));
			ASSERT_THAT(AreEqual(0, SoundContainer::FindEntryValueBindings(Action.Get(), ContainerPath, 0).Num()));
			ASSERT_THAT(IsFalse(SoundContainer::ResetValuesOfBoundWaves(MutableAction, *Sounds, ContainerPath)));

			// Bound, the second wave can be any wave: its values go back to their defaults without their bindings, and the first
			// entry keeps its own.
			const FName SecondWavePath = SoundContainer::MakeWavePropertyPath(ContainerPath, 1);
			MutableAction.AddPropertyBinding("Wave", SecondWavePath);
			ASSERT_THAT(IsTrue(SoundContainer::ResetValuesOfBoundWaves(MutableAction, *Sounds, ContainerPath)));
			Second = Sounds->SoundData[1].EntryData.GetMutablePtr<FSoundContainerEntryPlaybackData>();
			First = Sounds->SoundData[0].EntryData.GetMutablePtr<FSoundContainerEntryPlaybackData>();
			ASSERT_THAT(IsTrue(First && Second));
			CA_ASSUME(First && Second);
			ASSERT_THAT(IsTrue(Second->StartTime == 0.0f && Second->Volume == 0.0f));
			ASSERT_THAT(IsTrue(First->StartTime == 0.5f));
			ASSERT_THAT(IsTrue(Action.Get().GetBoundParameterForProperty(SecondVolumePath).IsNone()));
			ASSERT_THAT(AreEqual(FName("Wave"), Action.Get().GetBoundParameterForProperty(SecondWavePath)));

			// Held there, nothing is left to change.
			ASSERT_THAT(IsFalse(SoundContainer::ResetValuesOfBoundWaves(MutableAction, *Sounds, ContainerPath)));
		}

		TEST_METHOD(PlaySoundPlaysAPickWithItsStackedValues)
		{
			using namespace SoundContainerTestPrivate;

			// The sound plays only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);

			// Runs the device's commands here, so the sound the play starts is there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// A selector of one wave, -6 dB and +12 st shared, with the wave's own -6 dB, -5 st and low pass stacked on them.
			const FName HandleName = "TestStacked";
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			USubsonicEventCollection* Collection = MakePlaySoundCollection(*PlaySoundStruct, *Consumer, HandleName, *MakeWave(), MakeMode<FSoundContainerMode_Random>(),
				[](FSoundContainer& Sounds)
				{
					FSoundContainerPlaybackData& Shared = Sounds.ContainerData.GetMutable<FSoundContainerPlaybackData>();
					Shared.Volume = -6.0f;
					Shared.PitchShift = 12.0f;
					Shared.LowpassCutoff = 8000.0f;
					if (FSoundContainerEntryPlaybackData* Entry = Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0))
					{
						Entry->Volume = -6.0f;
						Entry->PitchShift = -5.0f;
						Entry->LowpassCutoff = 2000.0f;
						Entry->StartTime = 0.25f;
					}
				}, Action);
			ASSERT_THAT(IsNotNull(Collection));
			CA_ASSUME(Collection);

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			ASSERT_THAT(IsTrue(Host.GetExecutor()->ExecuteEvent(Core::PlayEventName, FSubsonicParameterStore())));

			// The device plays the sound with the stacked values: -12 dB, +7 st and the entry's low pass, the lower of the two.
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindPlayingSound(Host, HandleName);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			const FDeviceSound DeviceSound = ReadDeviceSound(Sound->GetAudioComponentID());
			ASSERT_THAT(AreEqual(1, DeviceSound.Num));
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-12.0f), DeviceSound.VolumeMultiplier, 0.001f));
			ASSERT_THAT(IsNear(::Audio::GetFrequencyMultiplier(7.0f), DeviceSound.PitchMultiplier, 0.001f));
			ASSERT_THAT(IsTrue(DeviceSound.bEnableLowPassFilter));
			ASSERT_THAT(IsNear(2000.0f, DeviceSound.LowPassFilterFrequency, 0.01f));
			Sound->Stop();
		}

		TEST_METHOD(PlaySoundHearsALiveEditOfTheValuesItPlaysWith)
		{
			using namespace SoundContainerTestPrivate;

			// The sound plays only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USoundWave* Wave = FindTimedWave(0.2f);
			if (!Wave)
			{
				TestRunner->AddWarning(TEXT("The engine has no wave of a fifth of a second or more that does not loop; skipping."));
				return;
			}

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules && Consumer->PushAuditionValues));
			CA_ASSUME(Consumer && Consumer->Rules && Consumer->PushAuditionValues);

			// Runs the device's commands here, so the sound the play starts, and each edit sent to it, are there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// A selector of one wave, -6 dB shared with the wave's own -6 dB stacked on it.
			const FName HandleName = "TestLive";
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			USubsonicEventCollection* Collection = MakePlaySoundCollection(*PlaySoundStruct, *Consumer, HandleName, *Wave, MakeMode<FSoundContainerMode_Random>(),
				[](FSoundContainer& Sounds)
				{
					Sounds.ContainerData.GetMutable<FSoundContainerPlaybackData>().Volume = -6.0f;
					if (FSoundContainerEntryPlaybackData* Entry = Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0))
					{
						Entry->Volume = -6.0f;
					}
				}, Action);
			ASSERT_THAT(IsNotNull(Collection));
			CA_ASSUME(Collection);

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			ASSERT_THAT(IsTrue(Host.GetExecutor()->ExecuteEvent(Core::PlayEventName, FSubsonicParameterStore())));
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindPlayingSound(Host, HandleName);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-12.0f), ReadDeviceSound(Sound->GetAudioComponentID()).VolumeMultiplier, 0.001f));

			// A live edit of the shared level reaches the playing sound, the wave's own level still stacked on it.
			FSoundContainer* Sounds = FindContainer(Action, *Consumer);
			ASSERT_THAT(IsNotNull(Sounds));
			CA_ASSUME(Sounds);
			Sounds->ContainerData.GetMutable<FSoundContainerPlaybackData>().Volume = -3.0f;
			Consumer->PushAuditionValues(Host.GetExecutor()->GetExecutor(), Action.Get());
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-9.0f), ReadDeviceSound(Sound->GetAudioComponentID()).VolumeMultiplier, 0.001f));

			// A selector can hold the wave in entries with values of their own: the push sends those of the entry the play
			// picked, here the second, not those of the first entry that holds the wave.
			const FSoundContainerEntry FirstEntry = Sounds->SoundData[0];
			Sounds->SoundData.Add(FirstEntry);
			FSoundContainerEntryPlaybackData* SecondEntry = Sounds->GetMutableEntryData<FSoundContainerEntryPlaybackData>(1);
			ASSERT_THAT(IsNotNull(SecondEntry));
			CA_ASSUME(SecondEntry);
			SecondEntry->Volume = -12.0f;
			Sound->SetContainerEntryIndex(1);
			Consumer->PushAuditionValues(Host.GetExecutor()->GetExecutor(), Action.Get());
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-15.0f), ReadDeviceSound(Sound->GetAudioComponentID()).VolumeMultiplier, 0.001f));

			// A sound playing a wave the action no longer holds keeps what it has until the event plays again.
			for (FSoundContainerEntry& Entry : Sounds->SoundData)
			{
				Entry.SoundWave = MakeWave();
			}
			Sounds->ContainerData.GetMutable<FSoundContainerPlaybackData>().Volume = 0.0f;
			Consumer->PushAuditionValues(Host.GetExecutor()->GetExecutor(), Action.Get());
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-15.0f), ReadDeviceSound(Sound->GetAudioComponentID()).VolumeMultiplier, 0.001f));
			Sound->Stop();
		}

		TEST_METHOD(PlaySoundStartsWithItsModulationRoutingAndHearsALiveEditOfIt)
		{
			using namespace SoundContainerTestPrivate;

			// The sound plays only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules && Consumer->PushAuditionValues));
			CA_ASSUME(Consumer && Consumer->Rules && Consumer->PushAuditionValues);

			// Runs the device's commands here, so the sound the play starts, and each edit sent to it, are there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// Play Sound's Modulation Routing modifier overrides the volume destination with a value of its own, which the sound
			// starts with, not only the routing.
			const FName HandleName = "TestRouted";
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			USubsonicEventCollection* Collection = MakePlaySoundCollection(*PlaySoundStruct, *Consumer, HandleName, *MakeWave(), MakeMode<FSoundContainerMode_Single>(),
				[](FSoundContainer& /*Sounds*/) {}, Action,
				[](TInstancedStruct<Core::FSubsonicEventActionBase>& PlayAction)
				{
					if (FSoundModulationDefaultRoutingSettings* Routing = FindModulationRouting(PlayAction))
					{
						Routing->VolumeRouting = EModulationRouting::Override;
						Routing->VolumeModulationDestination.Value = -6.0f;
					}
				});
			ASSERT_THAT(IsNotNull(Collection));
			CA_ASSUME(Collection);

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			ASSERT_THAT(IsTrue(Host.GetExecutor()->ExecuteEvent(Core::PlayEventName, FSubsonicParameterStore())));
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindPlayingSound(Host, HandleName);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			const FDeviceSound Started = ReadDeviceSound(Sound->GetAudioComponentID());
			ASSERT_THAT(AreEqual(1, Started.Num));
			ASSERT_THAT(IsTrue(Started.VolumeRouting == EModulationRouting::Override));
			ASSERT_THAT(IsNear(-6.0f, Started.VolumeModulationValue, 0.001f));

			// A live edit of the value reaches the playing sound.
			FSoundModulationDefaultRoutingSettings* Routing = FindModulationRouting(Action);
			ASSERT_THAT(IsNotNull(Routing));
			CA_ASSUME(Routing);
			Routing->VolumeModulationDestination.Value = -12.0f;
			Consumer->PushAuditionValues(Host.GetExecutor()->GetExecutor(), Action.Get());
			ASSERT_THAT(IsNear(-12.0f, ReadDeviceSound(Sound->GetAudioComponentID()).VolumeModulationValue, 0.001f));
			Sound->Stop();
		}

		TEST_METHOD(PlaySoundStartedInItsFadeOutStartsFromTheLevelTheFadeReached)
		{
			using namespace SoundContainerTestPrivate;

			// The sound plays only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			// A wave that can seek, so the play starts where its entry says.
			USoundWave* Wave = FindTimedWave(0.2f);
			if (!Wave || !Wave->IsSeekable())
			{
				TestRunner->AddWarning(TEXT("The engine has no seekable wave of a fifth of a second or more that does not loop; skipping."));
				return;
			}

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);

			// Runs the device's commands here, so the sound the play starts, and the fade sent to it, are there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;

			// A window that ends at eight tenths of the wave, fading out over the four tenths before, played from six tenths:
			// half way through its fade out, so the sound fades out at once, from half its level.
			const FName HandleName = "TestInFade";
			const float Duration = Wave->GetDuration();
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			USubsonicEventCollection* Collection = MakePlaySoundCollection(*PlaySoundStruct, *Consumer, HandleName, *Wave, MakeMode<FSoundContainerMode_Single>(),
				[Duration](FSoundContainer& Sounds)
				{
					if (FSoundContainerEntryPlaybackData* Entry = Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0))
					{
						Entry->StartTime = 0.6f * Duration;
						Entry->StopTime = 0.8f * Duration;
						Entry->DecayTime = 0.4f * Duration;
					}
				}, Action);
			ASSERT_THAT(IsNotNull(Collection));
			CA_ASSUME(Collection);

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			ASSERT_THAT(IsTrue(Host.GetExecutor()->ExecuteEvent(Core::PlayEventName, FSubsonicParameterStore())));
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindPlayingSound(Host, HandleName);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			const FDeviceSound DeviceSound = ReadDeviceSound(Sound->GetAudioComponentID());
			ASSERT_THAT(AreEqual(1, DeviceSound.Num));
			ASSERT_THAT(IsTrue(DeviceSound.bIsFadingOut));
			ASSERT_THAT(IsNear(0.5f, DeviceSound.FaderVolume, 0.01f));
			Sound->Stop();
		}

		TEST_METHOD(PlaySoundFadesAWaveOutAtItsWindowsEnd)
		{
			using namespace SoundContainerTestPrivate;

			// The sound plays only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Sound to play on; skipping."));
				return;
			}

			USoundWave* Wave = FindTimedWave(0.3f);
			if (!Wave)
			{
				TestRunner->AddWarning(TEXT("The engine has no wave of three tenths of a second or more that does not loop; skipping."));
				return;
			}

			const UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			ASSERT_THAT(IsNotNull(PlaySoundStruct));
			CA_ASSUME(PlaySoundStruct);
			const FSoundContainerConsumer* Consumer = SoundContainer::FindConsumer(*PlaySoundStruct);
			ASSERT_THAT(IsTrue(Consumer && Consumer->Rules));
			CA_ASSUME(Consumer && Consumer->Rules);

			// A window that ends at eight tenths of the wave, fading out over the four tenths before, so the timer's fade out
			// begins at four tenths of the wave, well before it would end on its own, and lasts long enough for a frame to see.
			// An octave down plays the wave at half speed, doubling both in wall time, so a short engine wave still leaves the
			// frames room to tell them apart.
			const FName HandleName = "TestTimed";
			const float Duration = Wave->GetDuration();
			const float PitchRatio = ::Audio::GetFrequencyMultiplier(-12.0f);
			TInstancedStruct<Core::FSubsonicEventActionBase> Action;
			LatentCollection.Reset(MakePlaySoundCollection(*PlaySoundStruct, *Consumer, HandleName, *Wave, MakeMode<FSoundContainerMode_Single>(),
				[Duration](FSoundContainer& Sounds)
				{
					Sounds.ContainerData.GetMutable<FSoundContainerPlaybackData>().PitchShift = -12.0f;
					if (FSoundContainerEntryPlaybackData* Entry = Sounds.GetMutableEntryData<FSoundContainerEntryPlaybackData>(0))
					{
						Entry->StopTime = 0.8f * Duration;
						Entry->DecayTime = 0.4f * Duration;
					}
				}, Action));
			ASSERT_THAT(IsTrue(LatentCollection.IsValid()));

			LatentSpawner = MakeUnique<FActorTestSpawner>();
			LatentHost = MakeUnique<FExecutorHost>();
			ASSERT_THAT(IsTrue(LatentHost->Start(*GetTransientPackage(), LatentSpawner->GetWorld(), *LatentCollection.Get())));
			const double StartSeconds = FPlatformTime::Seconds();
			ASSERT_THAT(IsTrue(LatentHost->GetExecutor()->ExecuteEvent(Core::PlayEventName, FSubsonicParameterStore())));
			const TSharedPtr<FSubsonicActiveSoundInstance> Played = FindPlayingSound(*LatentHost, HandleName);
			ASSERT_THAT(IsNotNull(Played));
			CA_ASSUME(Played);
			const uint64 AudioComponentID = Played->GetAudioComponentID();

			// The engine ticks the timer, which fades the sound out. The fade is seen while it runs, which a timer that stopped
			// the sound outright would never show, and timed where it is seen rather than once the wait moves on.
			const TSharedRef<double> FadeSeenSeconds = MakeShared<double>(-1.0);
			TestCommandBuilder
				.StartWhen([AudioComponentID, StartSeconds, FadeSeenSeconds]()
				{
					if (ReadDeviceSound(AudioComponentID).bIsFadingOut)
					{
						*FadeSeenSeconds = FPlatformTime::Seconds() - StartSeconds;
						return true;
					}
					return false;
				}, FTimespan::FromSeconds(5.0))
				.Then([this, FadeSeenSeconds, Duration, PitchRatio]()
				{
					// After most of the wait for the fade out, at four tenths of the wave in wall time, and before the window's
					// end, at eight tenths.
					ASSERT_THAT(IsTrue(*FadeSeenSeconds >= 0.3 * Duration / PitchRatio));
					ASSERT_THAT(IsTrue(*FadeSeenSeconds < 0.8 * Duration / PitchRatio));
				});
		}
#endif // WITH_EDITOR
	};
} // namespace UE::Subsonic::Test
