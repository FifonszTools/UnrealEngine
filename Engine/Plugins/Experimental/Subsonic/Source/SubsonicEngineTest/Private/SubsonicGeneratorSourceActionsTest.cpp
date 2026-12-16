// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioDeviceManager.h"
#include "Components/ActorTestSpawner.h"
#include "HAL/IConsoleManager.h"
#include "CQTest.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "Internationalization/Text.h"
#include "Metasound.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundSource.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StandardDataStores/SubsonicGeneratorSourceDataStore.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicExecutor.h"
#include "SubsonicExecutorHost.h"
#include "SubsonicExecutorHostTestAction.h"
#include "SubsonicHandles.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicValidation.h"
#include "Templates/Tuple.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::Subsonic::Test
{
	namespace GeneratorSourceActionsTestPrivate
	{
		using FActionStruct = TInstancedStruct<Core::FSubsonicEventActionBase>;

#if WITH_EDITOR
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
		TArray<FString> ValidateAction(const FActionStruct& Action)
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

		FSoundContainerEntry MakeEntry(USoundWave* Wave)
		{
			FSoundContainerEntry Entry;
			Entry.SoundWave = Wave;
			return Entry;
		}

		// The container of Context's Sound Container kind, which a new context holds. The mutable one switches a context in the
		// MetaSound kind to a new container first, so a test can always set one up.
		FSoundContainer& GetSounds(FGeneratorSourcePlayContext& Context)
		{
			return Context.SwitchToSounds();
		}

		const FSoundContainer& GetSounds(const FGeneratorSourcePlayContext& Context)
		{
			return *Context.FindSounds();
		}

		FActionStruct MakePlayAction(USoundWave* Sound)
		{
			FActionStruct Action = FActionStruct::Make<FSubsonicEventAction_GeneratorSourcePlay>();
			if (Sound)
			{
				GetSounds(Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context).SoundData = { MakeEntry(Sound) };
			}
			return Action;
		}

		USoundWave* MakeWave()
		{
			return NewObject<USoundWave>(GetTransientPackage());
		}

		template <typename ModeType>
		TInstancedStruct<FSoundContainerMode> MakeMode()
		{
			return TInstancedStruct<FSoundContainerMode>::Make<ModeType>();
		}

		// A MetaSound Source a source builder builds, which declares UE.Source and the Mono output format, and the OneShot
		// interface if bIsOneShot, so it registers and plays. It and its builder take names nothing else in the transient
		// package has, since a MetaSound built under its builder's name collides with it, which is fatal.
		UMetaSoundSource* MakeSourceMetaSound(const bool bIsOneShot)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
			FMetaSoundBuilderNodeInputHandle OnFinishedInput;
			TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
			const UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSourceBuilder::StaticClass(), "SubsonicPlaySourceTestBuilder"),
				OnPlayOutput, OnFinishedInput, AudioOutInputs, Result, EMetaSoundOutputAudioFormat::Mono, bIsOneShot);
			return Builder
				? Cast<UMetaSoundSource>(Builder->BuildNewMetaSound(MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSource::StaticClass(), "SubsonicPlaySourceTestSource")).GetObject())
				: nullptr;
		}

		// A MetaSound Patch a patch builder builds, declaring UE.Source if bDeclaresSource and the Mono output format if
		// bDeclaresOutputFormat, which a patch builder may add. Named as MakeSourceMetaSound names its MetaSound.
		UMetaSoundPatch* MakePatch(const bool bDeclaresSource, const bool bDeclaresOutputFormat)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			UMetaSoundPatchBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatchBuilder::StaticClass(), "SubsonicPlaySourceTestPatchBuilder"), Result);
			if (!Builder)
			{
				return nullptr;
			}

			if (bDeclaresSource)
			{
				Builder->AddInterface(Metasound::Frontend::SourceInterface::GetVersion().Name, Result);
			}
			if (bDeclaresOutputFormat)
			{
				Builder->AddInterface(Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name, Result);
			}
			return Cast<UMetaSoundPatch>(Builder->BuildNewMetaSound(MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatch::StaticClass(), "SubsonicPlaySourceTestPatch")).GetObject());
		}

		// A Play Source in its MetaSound kind, holding MetaSound, which the kind must take (see
		// FGeneratorSourcePlayContext::CanTakeMetaSound), or none.
		FActionStruct MakeMetaSoundPlayAction(UObject* MetaSound)
		{
			FActionStruct Action = FActionStruct::Make<FSubsonicEventAction_GeneratorSourcePlay>();
			Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.SwitchToMetaSound(MetaSound);
			return Action;
		}

#if WITH_EDITOR
		// No public API authors event-own parameters, so reach the Parameters member by reflection.
		FSubsonicParameterStore& GetEventParameters(Core::FSubsonicEvent& Event)
		{
			const FStructProperty* ParametersProperty = CastField<FStructProperty>(
				Core::FSubsonicEvent::StaticStruct()->FindPropertyByName(Core::FSubsonicEvent::GetParametersPropertyName()));
			check(ParametersProperty != nullptr);
			return *ParametersProperty->ContainerPtrToValuePtr<FSubsonicParameterStore>(&Event);
		}

		// A collection with an event of each name, each holding one Play Source conformed to Single mode with its wave.
		USubsonicEventCollection* MakeCollectionWithPlaySources(TConstArrayView<FName> EventNames)
		{
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			for (const FName EventName : EventNames)
			{
				Definition.AddEvent(EventName);
				if (Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName }))
				{
					FActionStruct PlayAction = MakePlayAction(MakeWave());
					PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.ConformSoundsToMode();
					ActionDefinition->SetAction(MoveTemp(PlayAction));
				}
			}
			return Collection;
		}

		// Renames OldName to NewName in Store's bag and notifies Collection as the Variables tab's rename does (see
		// ApplyChangesToPropertyDescs in PropertyBagDetails.cpp): the parameter keeps its ID under the new name, the bag
		// migrates to a struct made from the edited descs, and the notification's chain runs from the collection's
		// definition through PathToStore, then into the store's bag. The store and the bag are both named Parameters.
		void RenameAsTheVariablesTabDoes(USubsonicEventCollection& Collection, FSubsonicParameterStore& Store, TConstArrayView<FProperty*> PathToStore, FName OldName, FName NewName)
		{
			FInstancedPropertyBag& Bag = Store.GetParameters();
			TArray<FPropertyBagPropertyDesc> Descs(Bag.GetPropertyBagStruct()->GetPropertyDescs());
			for (FPropertyBagPropertyDesc& Desc : Descs)
			{
				if (Desc.Name == OldName)
				{
					Desc.Name = NewName;
				}
			}
			Bag.MigrateToNewBagStruct(UPropertyBag::GetOrCreateFromDescs(Descs));

			FProperty* DefinitionProperty = USubsonicEventCollection::StaticClass()->FindPropertyByName(USubsonicEventCollection::GetDefinitionPropertyName());
			FProperty* BagProperty = FSubsonicParameterStore::StaticStruct()->FindPropertyByName(FSubsonicParameterStore::GetParametersPropertyName());
			check(DefinitionProperty && BagProperty);
			FEditPropertyChain Chain;
			Chain.AddTail(DefinitionProperty);
			for (FProperty* Property : PathToStore)
			{
				Chain.AddTail(Property);
			}
			Chain.AddTail(BagProperty);
			Chain.SetActivePropertyNode(BagProperty);
			Chain.SetActiveMemberPropertyNode(DefinitionProperty);

			FPropertyChangedEvent ChangedEvent(BagProperty, EPropertyChangeType::ValueSet);
			FPropertyChangedChainEvent ChainEvent(Chain, ChangedEvent);
			UObject& CollectionObject = Collection;
			CollectionObject.PostEditChangeChainProperty(ChainEvent);
		}
#endif // WITH_EDITOR
	} // namespace GeneratorSourceActionsTestPrivate

	TEST_CLASS_WITH_FLAGS(SubsonicGeneratorSourceActionsTest, "Audio.Subsonic.Engine.GeneratorSourceActions",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		TEST_METHOD(ANewContextPlaysOneSoundWithThePlaybackValuesItReads)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// Single mode, with the shared playback values in place and the entry type conforming gives each entry.
			const FGeneratorSourcePlayContext Context;
			ASSERT_THAT(IsTrue(Context.IsSoundMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(IsNotNull(GetSounds(Context).ContainerData.GetPtr<FSoundContainerPlaybackData>()));
			ASSERT_THAT(IsTrue(FGeneratorSourcePlayContext::GetSoundRules().ContainerDataType == FSoundContainerPlaybackData::StaticStruct()));
			ASSERT_THAT(IsTrue(FGeneratorSourcePlayContext::GetSoundRules().EntryDataType == FSoundContainerEntryPlaybackData::StaticStruct()));

			// Single mode's one entry is there from the start, empty, so its values and their bindings have a place to live.
			ASSERT_THAT(AreEqual(1, GetSounds(Context).SoundData.Num()));
			ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[0].SoundWave.IsNull()));
			ASSERT_THAT(IsNotNull(GetSounds(Context).GetEntryData<FSoundContainerEntryPlaybackData>(0)));
		}

		TEST_METHOD(SingleModePlaysItsOneEntryOnlyWhileItHoldsAnExactWave)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			FGeneratorSourcePlayContext Context;
			FSoundContainerShuffle ShuffleState;
			const auto GetShuffleState = [&ShuffleState]() -> FSoundContainerShuffle&
			{
				return ShuffleState;
			};

			// Its one entry plays nothing until it holds a wave.
			ASSERT_THAT(AreEqual(INDEX_NONE, Context.PickSoundIndex(GetShuffleState)));
			USoundWave* Wave = MakeWave();
			GetSounds(Context).SoundData = { MakeEntry(Wave) };
			ASSERT_THAT(AreEqual(0, Context.PickSoundIndex(GetShuffleState)));
			ASSERT_THAT(IsTrue(Context.GetSound() == Wave));

			// The container holds exact SoundWaves only, so a wave of another class that C++ sets there, such as a MetaSound
			// Source, which plays from the MetaSound kind, gives no sound.
			GetSounds(Context).SoundData = { MakeEntry(NewObject<UMetaSoundSource>(GetTransientPackage())) };
			ASSERT_THAT(IsNull(Context.GetSound()));
		}

		TEST_METHOD(TheMetaSoundKindPlaysItsMetaSoundAndASwitchStartsEachKindAnew)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			UMetaSoundSource* MetaSound = MakeSourceMetaSound(/*bIsOneShot*/ true);
			ASSERT_THAT(IsNotNull(MetaSound));
			FSoundContainerShuffle ShuffleState;
			const auto GetShuffleState = [&ShuffleState]() -> FSoundContainerShuffle&
			{
				return ShuffleState;
			};

			// The MetaSound takes the container's place: nothing is picked, and the MetaSound is the sound a play plays, which
			// the source parameters apply to.
			FGeneratorSourcePlayContext Context;
			GetSounds(Context).SoundData = { MakeEntry(MakeWave()) };
			ASSERT_THAT(IsTrue(Context.SwitchToMetaSound(MetaSound)));
			ASSERT_THAT(IsNull(Context.FindSounds()));
			ASSERT_THAT(IsTrue(Context.FindMetaSound() == MetaSound));
			ASSERT_THAT(IsTrue(Context.GetSound() == MetaSound));
			ASSERT_THAT(IsFalse(Context.IsSoundMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(AreEqual(INDEX_NONE, Context.PickSoundIndex(GetShuffleState)));

			// Switching back starts a new container in Single mode, with its one entry empty and the values Play Source reads,
			// so the wave held before is gone.
			const FSoundContainer& Sounds = Context.SwitchToSounds();
			ASSERT_THAT(IsNull(Context.FindMetaSound()));
			ASSERT_THAT(IsTrue(Sounds.IsMode<FSoundContainerMode_Single>()));
			ASSERT_THAT(AreEqual(1, Sounds.SoundData.Num()));
			ASSERT_THAT(IsTrue(Sounds.SoundData[0].SoundWave.IsNull()));
			ASSERT_THAT(IsNotNull(Sounds.GetEntryData<FSoundContainerEntryPlaybackData>(0)));

			// A selector mode switches back too.
			ASSERT_THAT(IsTrue(Context.SwitchToMetaSound(MetaSound)));
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			ASSERT_THAT(IsNull(Context.FindMetaSound()));
			ASSERT_THAT(IsTrue(Context.IsSoundMode<FSoundContainerMode_Random>()));

			// None clears the MetaSound, in the MetaSound kind, which then plays nothing.
			ASSERT_THAT(IsTrue(Context.SwitchToMetaSound(nullptr)));
			ASSERT_THAT(IsNull(Context.FindSounds()));
			ASSERT_THAT(IsNull(Context.FindMetaSound()));
			ASSERT_THAT(IsNull(Context.GetSound()));
		}

		TEST_METHOD(TheMetaSoundKindTakesAMetaSoundThatDeclaresASourceAndPlaysOnlyASource)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A MetaSound Source and a MetaSound Patch that declare UE.Source and an output format are each one the kind takes.
			UMetaSoundSource* MetaSound = MakeSourceMetaSound(/*bIsOneShot*/ true);
			UMetaSoundPatch* SourcePatch = MakePatch(/*bDeclaresSource*/ true, /*bDeclaresOutputFormat*/ true);
			ASSERT_THAT(IsNotNull(MetaSound));
			ASSERT_THAT(IsNotNull(SourcePatch));
			ASSERT_THAT(IsTrue(FGeneratorSourcePlayContext::CanTakeMetaSound(*MetaSound)));
			ASSERT_THAT(IsTrue(FGeneratorSourcePlayContext::CanTakeMetaSound(*SourcePatch)));

			// A Generator Source plays only a MetaSound Source's generator, so the patch gives no sound and warns.
			const FActionStruct PlaySource = MakeMetaSoundPlayAction(MetaSound);
			ASSERT_THAT(IsTrue(PlaySource.Get<FSubsonicEventAction_GeneratorSourcePlay>().Context.GetSound() == MetaSound));
			const FActionStruct PlayPatch = MakeMetaSoundPlayAction(SourcePatch);
			ASSERT_THAT(IsTrue(PlayPatch.Get<FSubsonicEventAction_GeneratorSourcePlay>().Context.FindMetaSound() == SourcePatch));
			ASSERT_THAT(IsNull(PlayPatch.Get<FSubsonicEventAction_GeneratorSourcePlay>().Context.GetSound()));

			// One that lacks UE.Source or an output format is refused, which changes nothing, as is a SoundWave.
			for (const TPair<bool, bool>& Declares : { MakeTuple(false, true), MakeTuple(true, false) })
			{
				UMetaSoundPatch* Patch = MakePatch(Declares.Key, Declares.Value);
				ASSERT_THAT(IsNotNull(Patch));
				ASSERT_THAT(IsFalse(FGeneratorSourcePlayContext::CanTakeMetaSound(*Patch)));
				FGeneratorSourcePlayContext Context;
				ASSERT_THAT(IsFalse(Context.SwitchToMetaSound(Patch)));
				ASSERT_THAT(IsNotNull(Context.FindSounds()));
			}
			ASSERT_THAT(IsFalse(FGeneratorSourcePlayContext::CanTakeMetaSound(*MakeWave())));
		}

		TEST_METHOD(AnObjectParameterWhoseClassImplementsTheDocumentInterfaceDrivesTheMetaSound)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			// The member a binding on the MetaSound kind drives: an interface of the MetaSound document.
			const FProperty* MetaSoundTarget = FGeneratorSourcePlaySound_MetaSound::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FGeneratorSourcePlaySound_MetaSound, MetaSound));
			ASSERT_THAT(IsTrue(MetaSoundTarget && MetaSoundTarget->IsA<FInterfaceProperty>()));
			CA_ASSUME(MetaSoundTarget);

			const FName PatchName = "Patch";
			const FName SourceName = "Source";
			const FName WaveName = "Wave";
			const FName SoftName = "SoftPatch";
			FInstancedPropertyBag Bag;
			Bag.AddProperty(PatchName, EPropertyBagPropertyType::Object, UMetaSoundPatch::StaticClass());
			Bag.AddProperty(SourceName, EPropertyBagPropertyType::Object, UMetaSoundSource::StaticClass());
			Bag.AddProperty(WaveName, EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Bag.AddProperty(SoftName, EPropertyBagPropertyType::SoftObject, UMetaSoundPatch::StaticClass());
			UMetaSoundPatch* Patch = MakePatch(/*bDeclaresSource*/ true, /*bDeclaresOutputFormat*/ true);
			ASSERT_THAT(IsNotNull(Patch));
			ASSERT_THAT(IsTrue(Bag.SetValueObject(PatchName, Patch) == EPropertyBagResult::Success));
			const void* BagMemory = Bag.GetValue().GetMemory();
			const FProperty* PatchParameter = Bag.FindPropertyDescByName(PatchName)->CachedProperty;
			const FProperty* SourceParameter = Bag.FindPropertyDescByName(SourceName)->CachedProperty;
			const FProperty* WaveParameter = Bag.FindPropertyDescByName(WaveName)->CachedProperty;
			const FProperty* SoftParameter = Bag.FindPropertyDescByName(SoftName)->CachedProperty;

			// An object parameter whose class implements the interface binds, a MetaSound Patch or a MetaSound Source; a wave,
			// whose class does not, and a soft reference, which would need a load, do not.
			ASSERT_THAT(IsTrue(ArePropertiesBindingCompatible(PatchParameter, MetaSoundTarget)));
			ASSERT_THAT(IsTrue(ArePropertiesBindingCompatible(SourceParameter, MetaSoundTarget)));
			ASSERT_THAT(IsFalse(ArePropertiesBindingCompatible(WaveParameter, MetaSoundTarget)));
			ASSERT_THAT(IsFalse(ArePropertiesBindingCompatible(SoftParameter, MetaSoundTarget)));

			// The copy stores the object with its interface.
			FGeneratorSourcePlaySound_MetaSound Driven;
			ASSERT_THAT(IsTrue(CopyCompatibleValue(PatchParameter, PatchParameter->ContainerPtrToValuePtr<void>(BagMemory), MetaSoundTarget, MetaSoundTarget->ContainerPtrToValuePtr<void>(&Driven))));
			ASSERT_THAT(IsTrue(Driven.MetaSound.GetObject() == Patch));
			ASSERT_THAT(IsNotNull(Driven.MetaSound.GetInterface()));
		}

		TEST_METHOD(ASelectorKeepsOnlyExactWavesToPick)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			FSoundContainerShuffle ShuffleState;
			const auto GetShuffleState = [&ShuffleState]() -> FSoundContainerShuffle&
			{
				return ShuffleState;
			};

			// Conforming to a selector empties the entry of a wave of another class than SoundWave, so the one exact wave is
			// always the pick, under either rule.
			FGeneratorSourcePlayContext Context;
			GetSounds(Context).SoundData = { FSoundContainerEntry(), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())), MakeEntry(MakeWave()) };
			for (const TInstancedStruct<FSoundContainerMode>& Rule : { MakeMode<FSoundContainerMode_Random>(), MakeMode<FSoundContainerMode_Shuffle>() })
			{
				Context.SetSoundMode(Rule);
				ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[1].SoundWave.IsNull()));
				for (int32 Pick = 0; Pick < 16; ++Pick)
				{
					ASSERT_THAT(AreEqual(2, Context.PickSoundIndex(GetShuffleState)));
				}
			}

			// A selector has no one sound for the source parameters to apply to.
			ASSERT_THAT(IsNull(Context.GetSound()));
		}

		TEST_METHOD(ModeChangeKeepsOnlyWhatTheModePlaysAndEachEntrysValues)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			USoundWave* Wave = MakeWave();
			USoundWave* OtherWave = MakeWave();

			// Single mode's wave becomes the selector's first, with the window it played with, and only the first comes back.
			FGeneratorSourcePlayContext Context;
			GetSounds(Context).SoundData = { MakeEntry(Wave) };
			Context.ConformSoundsToMode();
			FSoundContainerEntryPlaybackData* ConformedEntry = GetSounds(Context).GetMutableEntryData<FSoundContainerEntryPlaybackData>(0);
			ASSERT_THAT(IsNotNull(ConformedEntry));
			ConformedEntry->StartTime = 0.25f;

			Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			ASSERT_THAT(AreEqual(1, GetSounds(Context).SoundData.Num()));
			ASSERT_THAT(IsNear(0.25f, GetSounds(Context).GetEntryData<FSoundContainerEntryPlaybackData>(0)->StartTime, UE_KINDA_SMALL_NUMBER));

			GetSounds(Context).SoundData.Add(MakeEntry(OtherWave));
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Single>());
			ASSERT_THAT(AreEqual(1, GetSounds(Context).SoundData.Num()));
			ASSERT_THAT(IsTrue(Context.GetSound() == Wave));

			// A selector with no waves comes back to Single mode with its one entry, empty, and the values it reads.
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			GetSounds(Context).SoundData.Reset();
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Single>());
			ASSERT_THAT(AreEqual(1, GetSounds(Context).SoundData.Num()));
			ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[0].SoundWave.IsNull()));
			ASSERT_THAT(IsNotNull(GetSounds(Context).GetEntryData<FSoundContainerEntryPlaybackData>(0)));

			// A wave of another class than SoundWave, which the container does not hold, does not carry into Selector mode. Its
			// entry is emptied in place, so the waves after it keep the indices their bindings name, and every entry gets the
			// playback values Play Source reads.
			GetSounds(Context).SoundData = { MakeEntry(Wave), MakeEntry(NewObject<USoundWaveProcedural>(GetTransientPackage())), MakeEntry(OtherWave) };
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			ASSERT_THAT(AreEqual(3, GetSounds(Context).SoundData.Num()));
			ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[0].SoundWave.Get() == Wave));
			ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[1].SoundWave.IsNull()));
			ASSERT_THAT(IsTrue(GetSounds(Context).SoundData[2].SoundWave.Get() == OtherWave));
			for (int32 Index = 0; Index < 3; ++Index)
			{
				ASSERT_THAT(IsNotNull(GetSounds(Context).GetEntryData<FSoundContainerEntryPlaybackData>(Index)));
			}
		}

		TEST_METHOD(SoundPathsNameTheContainerAndResolveIntoItsPlaybackData)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			ASSERT_THAT(AreEqual(FString(TEXT("Context.Sound.Container")), FSubsonicEventAction_GeneratorSourcePlay::MakeSoundsPropertyPath().ToString()));
			ASSERT_THAT(AreEqual(FString(TEXT("Context.Sound.Container.SoundData[2]")), FSubsonicEventAction_GeneratorSourcePlay::MakeSoundEntryPropertyPath(2).ToString()));
			ASSERT_THAT(AreEqual(FString(TEXT("Context.Sound.Container.SoundData[2].SoundWave")), FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(2).ToString()));

			// A binding reaches a wave, an entry's value and a shared value through the instanced playback data.
			FActionStruct Action = MakePlayAction(nullptr);
			FGeneratorSourcePlayContext& Context = Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context;
			GetSounds(Context).SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Shuffle>());

			const UScriptStruct* ActionStruct = Action.GetScriptStruct();
			for (const TCHAR* Path : { TEXT("Context.Sound.Container.SoundData[2].SoundWave"), TEXT("Context.Sound.Container.SoundData[2].EntryData.ReleaseTime"), TEXT("Context.Sound.Container.ContainerData.PitchShift") })
			{
				const Core::BindingUtils::FResolvedActionProperty Resolved = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionStruct, FName(Path));
				ASSERT_THAT(IsNotNull(Resolved.Property));
				ASSERT_THAT(IsNotNull(Resolved.ValueAddress));
			}

			const Core::BindingUtils::FResolvedActionProperty Release = Core::BindingUtils::ResolvePropertyByPath(Action.GetMemory(), ActionStruct, "Context.Sound.Container.SoundData[2].EntryData.ReleaseTime");
			ASSERT_THAT(IsTrue(Release.ValueAddress == &GetSounds(Context).GetMutableEntryData<FSoundContainerEntryPlaybackData>(2)->ReleaseTime));
		}

		TEST_METHOD(TheModesDecideWhetherASoundLoopsWhatTheNextPlayStopsAndHowManyMayPlay)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			USoundWave* Wave = MakeWave();

			// A new action plays a wave once, up to four at a time.
			const FActionStruct Action = MakePlayAction(Wave);
			const FSubsonicEventAction_GeneratorSourcePlay& Play = Action.Get<FSubsonicEventAction_GeneratorSourcePlay>();
			const FGeneratorSourceTrigger Default = FGeneratorSourceTrigger::Make(*Wave, Play.TriggerMode, GetSounds(Play.Context).PlaybackMode, Play.MaxCount);
			ASSERT_THAT(IsFalse(Default.bLoop));
			ASSERT_THAT(IsFalse(Default.bStoppedByNextPlay));
			ASSERT_THAT(IsFalse(Default.bSteal));
			ASSERT_THAT(AreEqual(4, Default.MaxCount));

			// Limit lets Max Count sounds play, and a Max Count below one is one.
			const FGeneratorSourceTrigger Limited = FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Limit, ESoundContainerPlaybackMode::OneShot, 2);
			ASSERT_THAT(IsTrue(Limited.CanPlay(1)));
			ASSERT_THAT(IsFalse(Limited.CanPlay(2)));
			const FGeneratorSourceTrigger AtLeastOne = FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Limit, ESoundContainerPlaybackMode::OneShot, 0);
			ASSERT_THAT(IsTrue(AtLeastOne.CanPlay(0)));
			ASSERT_THAT(IsFalse(AtLeastOne.CanPlay(1)));
			ASSERT_THAT(AreEqual(0, Limited.CountToSteal(2)));

			// Steal lets every play start, stopping the oldest sounds first to leave Max Count - 1 playing. At a Max Count of
			// 1, it plays one sound at a time.
			const FGeneratorSourceTrigger Stealing = FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Steal, ESoundContainerPlaybackMode::OneShot, 2);
			ASSERT_THAT(IsFalse(Stealing.bLoop));
			ASSERT_THAT(IsFalse(Stealing.bStoppedByNextPlay));
			ASSERT_THAT(IsTrue(Stealing.bSteal));
			ASSERT_THAT(IsTrue(Stealing.CanPlay(100)));
			ASSERT_THAT(AreEqual(0, Stealing.CountToSteal(1)));
			ASSERT_THAT(AreEqual(1, Stealing.CountToSteal(2)));
			ASSERT_THAT(AreEqual(3, Stealing.CountToSteal(4)));
			ASSERT_THAT(AreEqual(1, FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Steal, ESoundContainerPlaybackMode::OneShot, 1).CountToSteal(1)));

			// A loop never ends, so the next play stops it, whatever the trigger mode, with no limit.
			const FGeneratorSourceTrigger Loop = FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Limit, ESoundContainerPlaybackMode::Loop, 2);
			ASSERT_THAT(IsTrue(Loop.bLoop));
			ASSERT_THAT(IsTrue(Loop.bStoppedByNextPlay));
			ASSERT_THAT(IsTrue(Loop.CanPlay(100)));
			ASSERT_THAT(AreEqual(0, FGeneratorSourceTrigger::Make(*Wave, ESubsonicTriggerMode::Steal, ESoundContainerPlaybackMode::Loop, 2).CountToSteal(100)));

			// A MetaSound that does not declare the OneShot interface plays until stopped, so the next play stops it, with no
			// limit, whatever the modes; the playback mode never loops a MetaSound.
			const FGeneratorSourceTrigger MetaSound = FGeneratorSourceTrigger::Make(*NewObject<UMetaSoundSource>(GetTransientPackage()), ESubsonicTriggerMode::Limit, ESoundContainerPlaybackMode::Loop, 2);
			ASSERT_THAT(IsFalse(MetaSound.bLoop));
			ASSERT_THAT(IsTrue(MetaSound.bStoppedByNextPlay));
			ASSERT_THAT(IsTrue(MetaSound.CanPlay(100)));

			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
			FMetaSoundBuilderNodeInputHandle OnFinishedInput;
			TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
			// Distinct names: a MetaSound built under the builder's own name would collide with the builder in the transient
			// package, which is fatal.
			const UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSourceBuilder::StaticClass(), "SubsonicOneShotTestBuilder"),
				OnPlayOutput, OnFinishedInput, AudioOutInputs, Result, EMetaSoundOutputAudioFormat::Mono, true);
			ASSERT_THAT(IsNotNull(Builder));
			const UMetaSoundSource* OneShotMetaSound = Cast<UMetaSoundSource>(Builder->BuildNewMetaSound(
				MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSource::StaticClass(), "SubsonicOneShotTestSource")).GetObject());
			ASSERT_THAT(IsNotNull(OneShotMetaSound));

			// One that declares it follows the trigger mode as a wave does, but never loops.
			const FGeneratorSourceTrigger LimitedMetaSound = FGeneratorSourceTrigger::Make(*OneShotMetaSound, ESubsonicTriggerMode::Limit, ESoundContainerPlaybackMode::Loop, 2);
			ASSERT_THAT(IsFalse(LimitedMetaSound.bLoop));
			ASSERT_THAT(IsFalse(LimitedMetaSound.bStoppedByNextPlay));
			ASSERT_THAT(IsTrue(LimitedMetaSound.CanPlay(1)));
			ASSERT_THAT(IsFalse(LimitedMetaSound.CanPlay(2)));
			ASSERT_THAT(IsTrue(FGeneratorSourceTrigger::Make(*OneShotMetaSound, ESubsonicTriggerMode::Steal, ESoundContainerPlaybackMode::OneShot, 2).bSteal));
		}


		// Validation, Inspector visibility and load fixups are editor-only hooks.
#if WITH_EDITOR
		TEST_METHOD(PlaySourceWarnsUnlessItsContainerHoldsAnExactWave)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_NoSound") }, ValidateAction(MakePlayAction(nullptr))));
			ASSERT_THAT(AreEqual(0, ValidateAction(MakePlayAction(MakeWave())).Num()));

			// A wave of another class than SoundWave, which C++ or a binding's default can set, plays nothing.
			USoundWave* const RefusedWaves[] = { NewObject<UMetaSoundSource>(GetTransientPackage()), NewObject<USoundWaveProcedural>(GetTransientPackage()) };
			for (USoundWave* RefusedWave : RefusedWaves)
			{
				ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_RefusedWave") }, ValidateAction(MakePlayAction(RefusedWave))));
			}

			// A binding can supply the sound, which only the play can judge.
			FActionStruct BoundSound = MakePlayAction(nullptr);
			BoundSound.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().AddPropertyBinding("Sound", FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(0));
			ASSERT_THAT(AreEqual(0, ValidateAction(BoundSound).Num()));

			// Loop needs a wave the player can seek, else it plays once. Whether a wave seeks comes from the decoder of the
			// platform's runtime format, which only a context that renders audio has, so a transient wave seeks with an audio
			// device and not under -nosound; the warning follows it either way.
			FActionStruct LoopAction = MakePlayAction(MakeWave());
			GetSounds(LoopAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context).PlaybackMode = ESoundContainerPlaybackMode::Loop;
			const bool bIsSeekable = GetSounds(LoopAction.Get<FSubsonicEventAction_GeneratorSourcePlay>().Context).SoundData[0].SoundWave->IsSeekable();
			const TArray<FString> LoopFindings = bIsSeekable ? TArray<FString>() : TArray<FString>{ TEXT("GeneratorSourcePlay_LoopNotSeekable") };
			ASSERT_THAT(AreEqual(LoopFindings, ValidateAction(LoopAction)));

			// Single mode plays only the first of several.
			FActionStruct Action = MakePlayAction(MakeWave());
			GetSounds(Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context).SoundData.Add(MakeEntry(MakeWave()));
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_ExtraSounds") }, ValidateAction(Action)));
		}

		TEST_METHOD(PlaySourceWarnsUnlessItsMetaSoundIsASourceItCanPlay)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A MetaSound kind with no MetaSound plays nothing, unless a binding can supply one, which the play judges.
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("GeneratorSourcePlay_NoMetaSound") }, ValidateAction(MakeMetaSoundPlayAction(nullptr))));
			FActionStruct BoundMetaSound = MakeMetaSoundPlayAction(nullptr);
			BoundMetaSound.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().AddPropertyBinding("MetaSound", FSubsonicEventAction_GeneratorSourcePlay::MakeMetaSoundPropertyPath());
			ASSERT_THAT(AreEqual(0, ValidateAction(BoundMetaSound).Num()));

			UMetaSoundSource* MetaSound = MakeSourceMetaSound(/*bIsOneShot*/ true);
			UMetaSoundPatch* SourcePatch = MakePatch(/*bDeclaresSource*/ true, /*bDeclaresOutputFormat*/ true);
			UMetaSoundPatch* Patch = MakePatch(/*bDeclaresSource*/ false, /*bDeclaresOutputFormat*/ false);
			ASSERT_THAT(IsNotNull(MetaSound));
			ASSERT_THAT(IsNotNull(SourcePatch));
			ASSERT_THAT(IsNotNull(Patch));
			ASSERT_THAT(AreEqual(0, ValidateAction(MakeMetaSoundPlayAction(MetaSound)).Num()));

			// A MetaSound Patch that declares UE.Source and an output format plays nothing yet.
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("GeneratorSourcePlay_PatchNotPlayable") }, ValidateAction(MakeMetaSoundPlayAction(SourcePatch))));

			// One that does not, which the kind refuses, can still be held by data saved before it changed.
			FActionStruct HeldPatch = MakeMetaSoundPlayAction(nullptr);
			FGeneratorSourcePlaySound_MetaSound* Kind = HeldPatch.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.Sound.GetMutablePtr<FGeneratorSourcePlaySound_MetaSound>();
			ASSERT_THAT(IsNotNull(Kind));
			CA_ASSUME(Kind);
			Kind->MetaSound = TScriptInterface<IMetaSoundDocumentInterface>(Patch);
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("GeneratorSourcePlay_MetaSoundNotSource") }, ValidateAction(HeldPatch)));
		}

		TEST_METHOD(PlaySourceShowsTheModesItsSoundFollows)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			const FName TriggerModeName = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, TriggerMode);
			const FName MaxCountName = GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, MaxCount);
			ASSERT_THAT(IsTrue(MakePlayAction(nullptr).Get().IsPropertyVisible(TriggerModeName)));

			// A wave shows both modes, Max Count under either trigger mode, and neither while its container loops, as the next
			// play stops a loop.
			FActionStruct PlayWave = MakePlayAction(MakeWave());
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(MaxCountName)));
			PlayWave.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().TriggerMode = ESubsonicTriggerMode::Steal;
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(PlayWave.Get().IsPropertyVisible(MaxCountName)));
			PlayWave.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().TriggerMode = ESubsonicTriggerMode::Limit;
			GetSounds(PlayWave.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context).PlaybackMode = ESoundContainerPlaybackMode::Loop;
			ASSERT_THAT(IsFalse(PlayWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsFalse(PlayWave.Get().IsPropertyVisible(MaxCountName)));

			// A binding on the sounds can give a play a sound that plays once, so both modes show whatever its default plays.
			FActionStruct BoundLoopWave = PlayWave;
			BoundLoopWave.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().AddPropertyBinding("Sounds", "Context.Sound.Container");
			ASSERT_THAT(IsTrue(BoundLoopWave.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(BoundLoopWave.Get().IsPropertyVisible(MaxCountName)));

			// A MetaSound plays as its graph does, with no container and so no playback mode: one that declares the OneShot
			// interface follows the trigger mode, so it shows it.
			UMetaSoundSource* OneShotMetaSound = MakeSourceMetaSound(/*bIsOneShot*/ true);
			ASSERT_THAT(IsNotNull(OneShotMetaSound));
			const FActionStruct PlayOneShotMetaSound = MakeMetaSoundPlayAction(OneShotMetaSound);
			ASSERT_THAT(IsTrue(PlayOneShotMetaSound.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsTrue(PlayOneShotMetaSound.Get().IsPropertyVisible(MaxCountName)));

			// Any other plays until stopped, so the next play stops it: it shows neither.
			UMetaSoundSource* EndlessMetaSound = MakeSourceMetaSound(/*bIsOneShot*/ false);
			ASSERT_THAT(IsNotNull(EndlessMetaSound));
			FActionStruct PlayMetaSound = MakeMetaSoundPlayAction(EndlessMetaSound);
			ASSERT_THAT(IsFalse(PlayMetaSound.Get().IsPropertyVisible(TriggerModeName)));
			ASSERT_THAT(IsFalse(PlayMetaSound.Get().IsPropertyVisible(MaxCountName)));
			ASSERT_THAT(IsTrue(PlayMetaSound.Get().IsPropertyVisible(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Context))));

			// A selector switched to in its place plays waves, which show both.
			PlayMetaSound.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			ASSERT_THAT(IsTrue(PlayMetaSound.Get().IsPropertyVisible(TriggerModeName)));
		}

		TEST_METHOD(PlaySourceSelectorWarnsAboutEntriesNoPlayPlays)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			FActionStruct Action = MakePlayAction(nullptr);
			FGeneratorSourcePlayContext& Context = Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context;
			GetSounds(Context).Mode = MakeMode<FSoundContainerMode_Random>();
			ASSERT_THAT(AreEqual(TArray<FString>{ TEXT("SoundContainer_NoPlayableEntries") }, ValidateAction(Action)));

			// A wave of another class than SoundWave, which the container does not hold, is reported by its entry.
			GetSounds(Context).SoundData = { FSoundContainerEntry(), MakeEntry(NewObject<UMetaSoundSource>(GetTransientPackage())) };
			ASSERT_THAT(AreEqual((TArray<FString>{ TEXT("SoundContainer_RefusedWave"), TEXT("SoundContainer_NoPlayableEntries") }), ValidateAction(Action)));

			// An empty entry is never picked; one of another class would be, and is passed over.
			GetSounds(Context).SoundData.Add(MakeEntry(MakeWave()));
			ASSERT_THAT(AreEqual((TArray<FString>{ TEXT("SoundContainer_RefusedWave"), TEXT("SoundContainer_EmptyEntries"), TEXT("SoundContainer_UnplayableEntries") }), ValidateAction(Action)));

			GetSounds(Context).SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));

			// An entry whose wave a binding can supply is the play's to judge, so it counts as one a play can pick.
			GetSounds(Context).SoundData = { FSoundContainerEntry() };
			Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().AddPropertyBinding("Wave", FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(0));
			ASSERT_THAT(AreEqual(0, ValidateAction(Action).Num()));
		}

		TEST_METHOD(ARenamedParameterTakesItsBindingsIntoTheContainerAlong)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "TestEvent";
			ASSERT_THAT(IsNotNull(Definition.AddEvent(EventName)));
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			FActionStruct PlayAction = MakePlayAction(MakeWave());
			PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.ConformSoundsToMode();
			ActionDefinition->SetAction(MoveTemp(PlayAction));

			// A collection parameter driving the shared level and the first entry's fade-in, through the paths the card binds.
			const FName VolumePath = "Context.Sound.Container.ContainerData.Volume";
			const FName AttackPath = "Context.Sound.Container.SoundData[0].EntryData.AttackTime";
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(Action));
			Action->AddPropertyBinding("Level", VolumePath);
			Action->AddPropertyBinding("Level", AttackPath);
			ASSERT_THAT(IsTrue(FindStaleBindings(Definition, Collection->GetHandle()).IsEmpty()));

			// Renamed, the parameter leaves both bindings stale, and is the one parameter that can take them.
			CollectionParameters.RemovePropertyByName("Level");
			CollectionParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);
			const FStaleBindingsMap StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			const TArray<FStalePropertyHandle>* StaleLevel = StaleBindings.Find("Level");
			ASSERT_THAT(IsNotNull(StaleLevel));
			ASSERT_THAT(AreEqual(2, StaleLevel->Num()));
			ASSERT_THAT(AreEqual(FName("Gain"), FindRenameCandidate(Definition, "Level", *StaleLevel)));

			// Rebinding, as the rename prompt's Yes does, moves both paths to the new name.
			FOnStaleBindingsDetected& OnStaleBindingsDetected = Definition.GetOnStaleBindingsDetectedDelegate();
			const FDelegateHandle RebindHandle = OnStaleBindingsDetected.AddLambda([](const FStaleBindingsMap&, EStaleBindingResponse& OutResponse)
			{
				OutResponse = EStaleBindingResponse::Rebind;
			});
			Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */);
			OnStaleBindingsDetected.Remove(RebindHandle);

			const Core::FSubsonicEventActionDefinition* Rebound = Definition.FindAction(Core::FActionHandle{ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Rebound));
			ASSERT_THAT(AreEqual(FName("Gain"), Rebound->GetAction().Get().GetBoundParameterForProperty(VolumePath)));
			ASSERT_THAT(AreEqual(FName("Gain"), Rebound->GetAction().Get().GetBoundParameterForProperty(AttackPath)));
		}

		TEST_METHOD(AWaveParameterRenamedInPlaceTakesItsBindingPastAnotherOfItsType)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "TestEvent";
			ASSERT_THAT(IsNotNull(Definition.AddEvent(EventName)));
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			FActionStruct PlayAction = MakePlayAction(MakeWave());
			FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
			Play.Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			GetSounds(Play.Context).SoundData.Add(MakeEntry(MakeWave()));
			ActionDefinition->SetAction(MoveTemp(PlayAction));

			// A collection wave parameter driving the second entry's wave, as the lane's bind button binds it, beside another
			// wave parameter bound nowhere.
			const FName WavePath = SoundContainer::MakeWavePropertyPath("Context.Sound.Container", 1);
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Wave", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			CollectionParameters.AddProperty("Spare", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(Action));
			CA_ASSUME(Action);
			Action->AddPropertyBinding("Wave", WavePath);

			// The pass that finds no stale binding remembers the parameters' names.
			ASSERT_THAT(IsFalse(Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */)));

			// Renamed in place, as the Variables tab renames it, the parameter leaves the binding stale. By type, both wave
			// parameters bound nowhere could take it; the ID the rename kept picks the renamed one.
			ASSERT_THAT(IsTrue(CollectionParameters.RenameProperty("Wave", "Footstep") == EPropertyBagAlterationResult::Success));
			const FStaleBindingsMap StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			const TArray<FStalePropertyHandle>* StaleWave = StaleBindings.Find("Wave");
			ASSERT_THAT(IsNotNull(StaleWave));
			CA_ASSUME(StaleWave);
			ASSERT_THAT(AreEqual(1, StaleWave->Num()));
			ASSERT_THAT(AreEqual(FName("Footstep"), FindRenameCandidate(Definition, "Wave", *StaleWave)));

			// Rebinding, as the rename prompt's Yes does, moves the wave's binding to the new name.
			FOnStaleBindingsDetected& OnStaleBindingsDetected = Definition.GetOnStaleBindingsDetectedDelegate();
			const FDelegateHandle RebindHandle = OnStaleBindingsDetected.AddLambda([](const FStaleBindingsMap&, EStaleBindingResponse& OutResponse)
			{
				OutResponse = EStaleBindingResponse::Rebind;
			});
			Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */);
			OnStaleBindingsDetected.Remove(RebindHandle);

			const Core::FSubsonicEventActionDefinition* Rebound = Definition.FindAction(Core::FActionHandle{ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Rebound));
			CA_ASSUME(Rebound);
			ASSERT_THAT(AreEqual(FName("Footstep"), Rebound->GetAction().Get().GetBoundParameterForProperty(WavePath)));
		}

		TEST_METHOD(AVariablesTabRenameOfAPublicCollectionWaveKeepsItsBindingAndAccess)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "TestEvent";
			ASSERT_THAT(IsNotNull(Definition.AddEvent(EventName)));
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			FActionStruct PlayAction = MakePlayAction(MakeWave());
			PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.ConformSoundsToMode();
			ActionDefinition->SetAction(MoveTemp(PlayAction));

			// A collection wave parameter driving the lane's wave, beside another wave parameter bound nowhere, so only the
			// ID the rename keeps tells which one was renamed.
			const FName WavePath = SoundContainer::MakeWavePropertyPath("Context.Sound.Container", 0);
			FSubsonicParameterStore& Store = Definition.GetMutableParameters();
			Store.GetParameters().AddProperty("Wave", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Store.GetParameters().AddProperty("Spare", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(Action));
			CA_ASSUME(Action);
			Action->AddPropertyBinding("Wave", WavePath);
			Store.SetMemberAccess("Wave", ESubsonicMemberAccess::Public);

			// The pass the editor runs as it opens remembers the parameters' names.
			Definition.RemoveStaleBindings(Collection->GetHandle());

			// The rename reaches the stale-binding prompt, whose Yes moves the binding to the new name.
			int32 NumPrompts = 0;
			FOnStaleBindingsDetected& OnStaleBindingsDetected = Definition.GetOnStaleBindingsDetectedDelegate();
			const FDelegateHandle RebindHandle = OnStaleBindingsDetected.AddLambda([&NumPrompts](const FStaleBindingsMap&, EStaleBindingResponse& OutResponse)
			{
				++NumPrompts;
				OutResponse = EStaleBindingResponse::Rebind;
			});
			FProperty* StoreProperty = Core::FSubsonicEventCollectionDefinition::StaticStruct()->FindPropertyByName(Core::FSubsonicEventCollectionDefinition::GetParametersPropertyName());
			ASSERT_THAT(IsNotNull(StoreProperty));
			const TArray<FProperty*> PathToStore = { StoreProperty };
			RenameAsTheVariablesTabDoes(*Collection, Store, PathToStore, "Wave", "Footstep");
			OnStaleBindingsDetected.Remove(RebindHandle);

			ASSERT_THAT(AreEqual(1, NumPrompts));
			const Core::FSubsonicEventActionDefinition* Rebound = Definition.FindAction(Core::FActionHandle{ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Rebound));
			CA_ASSUME(Rebound);
			ASSERT_THAT(AreEqual(FName("Footstep"), Rebound->GetAction().Get().GetBoundParameterForProperty(WavePath)));

			// The parameter stays Public under its new name, so a cook keeps it.
			ASSERT_THAT(IsTrue(Store.GetMemberAccess("Footstep") == ESubsonicMemberAccess::Public));
			ASSERT_THAT(IsTrue(Store.GetMemberAccess("Wave") == ESubsonicMemberAccess::Private));

			// An undo restores the old name, its binding and its access level together, as the transaction holds them, and the
			// parameter stays Public: the stores take the names as they stand rather than read the undo as a rename back.
			Store.SetMemberAccess("Footstep", ESubsonicMemberAccess::Private);
			TArray<FPropertyBagPropertyDesc> Descs(Store.GetParameters().GetPropertyBagStruct()->GetPropertyDescs());
			for (FPropertyBagPropertyDesc& Desc : Descs)
			{
				if (Desc.Name == "Footstep")
				{
					Desc.Name = "Wave";
				}
			}
			Store.GetParameters().MigrateToNewBagStruct(UPropertyBag::GetOrCreateFromDescs(Descs));
			Store.SetMemberAccess("Wave", ESubsonicMemberAccess::Public);
			Core::FSubsonicEventActionDefinition* UndoneDefinition = Definition.FindMutableAction(Core::FActionHandle{ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(UndoneDefinition));
			CA_ASSUME(UndoneDefinition);
			Core::FSubsonicEventActionBase* UndoneAction = UndoneDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(UndoneAction));
			CA_ASSUME(UndoneAction);
			UndoneAction->RemovePropertyBinding(WavePath);
			UndoneAction->AddPropertyBinding("Wave", WavePath);
			UObject& CollectionObject = *Collection;
			CollectionObject.PostEditUndo();
			ASSERT_THAT(IsTrue(Store.GetMemberAccess("Wave") == ESubsonicMemberAccess::Public));
			ASSERT_THAT(AreEqual(FName("Wave"), UndoneAction->GetBoundParameterForProperty(WavePath)));
		}

		TEST_METHOD(AVariablesTabRenameOfAnEventContainerRebindsTheWholeContainer)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const FName EventName = "TestEvent";
			Core::FSubsonicEvent* Event = Definition.AddEvent(EventName);
			ASSERT_THAT(IsNotNull(Event));
			CA_ASSUME(Event);
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction(EventHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			FActionStruct PlayAction = MakePlayAction(MakeWave());
			PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context.ConformSoundsToMode();
			ActionDefinition->SetAction(MoveTemp(PlayAction));

			// An event container parameter supplying the whole container, beside another container parameter bound nowhere.
			const FName ContainerPath = "Context.Sound.Container";
			FSubsonicParameterStore& Store = GetEventParameters(*Event);
			Store.GetParameters().AddProperty("Sounds", EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
			Store.GetParameters().AddProperty("Spare", EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(Action));
			CA_ASSUME(Action);
			Action->AddPropertyBinding("Sounds", ContainerPath);
			Definition.RemoveStaleBindings(Collection->GetHandle());

			// The event's store sits in the Events map, whose element the chain leaves out, as the Details view builds it.
			int32 NumPrompts = 0;
			FOnStaleBindingsDetected& OnStaleBindingsDetected = Definition.GetOnStaleBindingsDetectedDelegate();
			const FDelegateHandle RebindHandle = OnStaleBindingsDetected.AddLambda([&NumPrompts](const FStaleBindingsMap&, EStaleBindingResponse& OutResponse)
			{
				++NumPrompts;
				OutResponse = EStaleBindingResponse::Rebind;
			});
			FProperty* EventsProperty = Core::FSubsonicEventCollectionDefinition::StaticStruct()->FindPropertyByName(Core::FSubsonicEventCollectionDefinition::GetEventsPropertyName());
			FProperty* StoreProperty = Core::FSubsonicEvent::StaticStruct()->FindPropertyByName(Core::FSubsonicEvent::GetParametersPropertyName());
			ASSERT_THAT(IsNotNull(EventsProperty));
			ASSERT_THAT(IsNotNull(StoreProperty));
			const TArray<FProperty*> PathToStore = { EventsProperty, StoreProperty };
			RenameAsTheVariablesTabDoes(*Collection, Store, PathToStore, "Sounds", "Footsteps");
			OnStaleBindingsDetected.Remove(RebindHandle);

			ASSERT_THAT(AreEqual(1, NumPrompts));
			const Core::FSubsonicEventActionDefinition* Rebound = Definition.FindAction(Core::FActionHandle{ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Rebound));
			CA_ASSUME(Rebound);
			ASSERT_THAT(AreEqual(FName("Footsteps"), Rebound->GetAction().Get().GetBoundParameterForProperty(ContainerPath)));
		}

		TEST_METHOD(ARenameFindsItsParameterOnlyWhereTheBindingCanReadIt)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "Bound";
			const FName OtherEventName = "Other";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName, OtherEventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			const Core::FEventHandle OtherEventHandle{ .Collection = Collection->GetHandle(), .EventName = OtherEventName };
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			Core::FSubsonicEvent* OtherEvent = Definition.FindMutableEvent(OtherEventHandle);
			ASSERT_THAT(IsNotNull(Event));
			ASSERT_THAT(IsNotNull(OtherEvent));

			// An event parameter drives a nested value; another event has a parameter of the same type, unbound.
			const FName VolumePath = "Context.Sound.Container.ContainerData.Volume";
			FInstancedPropertyBag& EventParameters = GetEventParameters(*Event).GetParameters();
			EventParameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			GetEventParameters(*OtherEvent).GetParameters().AddProperty("Elsewhere", EPropertyBagPropertyType::Float);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(ActionDefinition));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Level", VolumePath);

			// Removed, the parameter has no candidate: the other event's is one this action cannot read.
			EventParameters.RemovePropertyByName("Level");
			FStaleBindingsMap StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			ASSERT_THAT(IsNotNull(StaleBindings.Find("Level")));
			ASSERT_THAT(IsTrue(FindRenameCandidate(Definition, "Level", StaleBindings["Level"]).IsNone()));

			// Renamed within its own event, it is found there.
			EventParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);
			StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			ASSERT_THAT(AreEqual(FName("Gain"), FindRenameCandidate(Definition, "Level", StaleBindings["Level"])));

			// A removed collection parameter bound in both events takes no event's parameter, which the other event's
			// actions could not read.
			EventParameters.RemovePropertyByName("Gain");
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Shared", EPropertyBagPropertyType::Float);
			Core::FSubsonicEventActionDefinition* OtherActionDefinition = Definition.FindMutableAction({ .Event = OtherEventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(OtherActionDefinition));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Shared", "Context.Sound.Container.SoundData[0].EntryData.AttackTime");
			OtherActionDefinition->GetMutableActionBase()->AddPropertyBinding("Shared", VolumePath);
			CollectionParameters.RemovePropertyByName("Shared");
			EventParameters.AddProperty("OnlyHere", EPropertyBagPropertyType::Float);
			StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			ASSERT_THAT(IsNotNull(StaleBindings.Find("Shared")));
			ASSERT_THAT(IsTrue(FindRenameCandidate(Definition, "Shared", StaleBindings["Shared"]).IsNone()));
		}

		TEST_METHOD(ARenameFindsACollectionParameterPastAnEventOneOfAnotherType)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Event));
			ASSERT_THAT(IsNotNull(ActionDefinition));

			// A collection float takes over a removed parameter's float binding even where the event defines that name as a
			// type that cannot drive it, as the binding reads past that one to the collection's.
			const FName VolumePath = "Context.Sound.Container.ContainerData.Volume";
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Level", VolumePath);
			CollectionParameters.RemovePropertyByName("Level");
			CollectionParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);
			GetEventParameters(*Event).GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Object, UObject::StaticClass());

			const FStaleBindingsMap StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			ASSERT_THAT(IsNotNull(StaleBindings.Find("Level")));
			ASSERT_THAT(AreEqual(FName("Gain"), FindRenameCandidate(Definition, "Level", StaleBindings["Level"])));
		}

		TEST_METHOD(ABindingReadsPastAnEventParameterThatCannotDriveIt)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Event));
			ASSERT_THAT(IsNotNull(ActionDefinition));

			// The event's object Gain cannot drive a float, so a float bound to Gain reads the collection's, as the runtime
			// reads it: the binding is not stale, and binding copies the collection's value into the field.
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);
			ASSERT_THAT(IsTrue(CollectionParameters.SetValueFloat("Gain", -9.0f) == EPropertyBagResult::Success));
			GetEventParameters(*Event).GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Object, UObject::StaticClass());
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Gain", "Context.Sound.Container.ContainerData.Volume");
			ASSERT_THAT(IsTrue(FindStaleBindings(Definition, Collection->GetHandle()).IsEmpty()));

			Definition.BindAllParameters();
			const FSubsonicEventAction_GeneratorSourcePlay* Play = ActionDefinition->GetAction().GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(Play));
			const FSoundContainerPlaybackData* Shared = GetSounds(Play->Context).ContainerData.GetPtr<FSoundContainerPlaybackData>();
			ASSERT_THAT(IsNotNull(Shared));
			ASSERT_THAT(IsNear(-9.0f, Shared->Volume, UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(ACollectionParameterOfAnotherTypeHidesAnAncestorsOnlyWhenPublic)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Parent = NewObject<USubsonicEventCollection>(GetTransientPackage());
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = { .Collection = Collection->GetHandle(), .EventName = EventName }, .Index = 0 });
			ASSERT_THAT(IsNotNull(ActionDefinition));

			// A float bound to the ancestor's float Gain, public, as a cooked build keeps it, reads it: the binding is not stale.
			FInstancedPropertyBag& AncestorParameters = Parent->GetMutableDefinition().GetMutableParameters().GetParameters();
			AncestorParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);
			Parent->GetMutableDefinition().GetMutableParameters().SetMemberAccess("Gain", ESubsonicMemberAccess::Public);
			ASSERT_THAT(IsTrue(AncestorParameters.SetValueFloat("Gain", -9.0f) == EPropertyBagResult::Success));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Gain", "Context.Sound.Container.ContainerData.Volume");
			ASSERT_THAT(IsTrue(FindStaleBindings(Definition, Collection->GetHandle()).IsEmpty()));

			// The collection's own object Gain, private as a new parameter is, is passed over, as a cooked build strips it:
			// the binding still reads the ancestor's, and binding copies that value into the field.
			FSubsonicParameterStore& CollectionStore = Definition.GetMutableParameters();
			CollectionStore.GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Object, UObject::StaticClass());
			ASSERT_THAT(IsTrue(FindStaleBindings(Definition, Collection->GetHandle()).IsEmpty()));
			Definition.BindAllParameters();
			const FSubsonicEventAction_GeneratorSourcePlay* Play = ActionDefinition->GetAction().GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(Play));
			const FSoundContainerPlaybackData* Shared = GetSounds(Play->Context).ContainerData.GetPtr<FSoundContainerPlaybackData>();
			ASSERT_THAT(IsNotNull(Shared));
			ASSERT_THAT(IsNear(-9.0f, Shared->Volume, UE_KINDA_SMALL_NUMBER));

			// Made public, it is the one parameter of the name a cooked build keeps, and it cannot drive the field.
			CollectionStore.SetMemberAccess("Gain", ESubsonicMemberAccess::Public);
			ASSERT_THAT(IsNotNull(FindStaleBindings(Definition, Collection->GetHandle()).Find("Gain")));
		}

		TEST_METHOD(ABindingInsideABoundStructSeedsItsOwnValue)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = { .Collection = Collection->GetHandle(), .EventName = EventName }, .Index = 0 });
			ASSERT_THAT(IsNotNull(ActionDefinition));

			// An instanced struct parameter for the shared values, and a float for the level alone.
			FSoundContainerPlaybackData SharedValues;
			SharedValues.Volume = -6.0f;
			SharedValues.PitchShift = 3.0f;
			const FInstancedStruct SharedValue = FInstancedStruct::Make(SharedValues);
			FInstancedPropertyBag& Parameters = Definition.GetMutableParameters().GetParameters();
			Parameters.AddProperty("Shared", EPropertyBagPropertyType::Struct, FInstancedStruct::StaticStruct());
			Parameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			ASSERT_THAT(IsTrue(Parameters.SetValueStruct("Shared", FConstStructView(FInstancedStruct::StaticStruct(), reinterpret_cast<const uint8*>(&SharedValue))) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueFloat("Level", -12.0f) == EPropertyBagResult::Success));

			// The level bound first and the struct after: binding seeds the struct, then the level inside it, as a play reads
			// them, so the authored values are the ones that play.
			Core::FSubsonicEventActionBase* Action = ActionDefinition->GetMutableActionBase();
			Action->AddPropertyBinding("Level", "Context.Sound.Container.ContainerData.Volume");
			Action->AddPropertyBinding("Shared", "Context.Sound.Container.ContainerData");
			Definition.BindAllParameters();
			const FSubsonicEventAction_GeneratorSourcePlay* Play = ActionDefinition->GetAction().GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(Play));
			const FSoundContainerPlaybackData* Seeded = GetSounds(Play->Context).ContainerData.GetPtr<FSoundContainerPlaybackData>();
			ASSERT_THAT(IsNotNull(Seeded));
			ASSERT_THAT(IsNear(-12.0f, Seeded->Volume, UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsNear(3.0f, Seeded->PitchShift, UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(ARenameNeverTakesBindingsToAParameterAnEventOneComesBefore)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FEventHandle EventHandle{ .Collection = Collection->GetHandle(), .EventName = EventName };
			Core::FSubsonicEvent* Event = Definition.FindMutableEvent(EventHandle);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction({ .Event = EventHandle, .Index = 0 });
			ASSERT_THAT(IsNotNull(Event));
			ASSERT_THAT(IsNotNull(ActionDefinition));

			// A collection float renamed to a name the event defines as a float of its own: under the new name the bindings
			// would read the event's, so the rename finds no candidate rather than misbind them.
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Level", "Context.Sound.Container.ContainerData.Volume");
			GetEventParameters(*Event).GetParameters().AddProperty("Gain", EPropertyBagPropertyType::Float);
			CollectionParameters.RemovePropertyByName("Level");
			CollectionParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);

			const FStaleBindingsMap StaleBindings = FindStaleBindings(Definition, Collection->GetHandle());
			ASSERT_THAT(IsNotNull(StaleBindings.Find("Level")));
			ASSERT_THAT(IsTrue(FindRenameCandidate(Definition, "Level", StaleBindings["Level"]).IsNone()));

			// A collection float the event's own comes before is no candidate, so it leaves a new one the only candidate.
			CollectionParameters.AddProperty("New", EPropertyBagPropertyType::Float);
			ASSERT_THAT(AreEqual(FName("New"), FindRenameCandidate(Definition, "Level", StaleBindings["Level"])));
		}

		TEST_METHOD(ABindingInsideABoundStructSetsItsOwnField)
		{
			// An instanced struct parameter for the shared values, and a float for the level alone.
			FSoundContainerPlaybackData SharedValues;
			SharedValues.Volume = -6.0f;
			SharedValues.PitchShift = 3.0f;
			const FInstancedStruct SharedValue = FInstancedStruct::Make(SharedValues);
			FSubsonicParameterStore Store;
			FInstancedPropertyBag& Parameters = Store.GetParameters();
			Parameters.AddProperty("Shared", EPropertyBagPropertyType::Struct, FInstancedStruct::StaticStruct());
			Parameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			ASSERT_THAT(IsTrue(Parameters.SetValueStruct("Shared", FConstStructView(FInstancedStruct::StaticStruct(), reinterpret_cast<const uint8*>(&SharedValue))) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueFloat("Level", -12.0f) == EPropertyBagResult::Success));

			// The level's own binding sets it whichever binding came first, and the rest comes from the struct's, as Play
			// Source's Execute resolves its container.
			const FName SharedPath = "Sounds.ContainerData";
			const FName LevelPath = "Sounds.ContainerData.Volume";
			for (const bool bLevelFirst : { true, false })
			{
				FSubsonicResolveTestAction Action;
				Action.AddPropertyBinding(bLevelFirst ? FName("Level") : FName("Shared"), bLevelFirst ? LevelPath : SharedPath);
				Action.AddPropertyBinding(bLevelFirst ? FName("Shared") : FName("Level"), bLevelFirst ? SharedPath : LevelPath);

				Core::FExecutorContext Context;
				Context.ParameterStores.Add(&Store);
				Context.ActionScriptStruct = FSubsonicResolveTestAction::StaticStruct();
				const FSoundContainer Sounds = Action.ResolveSounds(Context);
				const FSoundContainerPlaybackData* Resolved = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
				ASSERT_THAT(IsNotNull(Resolved));
				ASSERT_THAT(IsNear(-12.0f, Resolved->Volume, UE_KINDA_SMALL_NUMBER));
				ASSERT_THAT(IsNear(3.0f, Resolved->PitchShift, UE_KINDA_SMALL_NUMBER));
			}
		}

		TEST_METHOD(ABindingOnTheWholeContainerSuppliesItUnderItsSharedValuesOwnBindings)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A container parameter of two waves that loop, picked at random, and a float for the level alone.
			USoundWave* FirstWave = MakeWave();
			USoundWave* SecondWave = MakeWave();
			FSoundContainer BoundSounds;
			BoundSounds.Mode = MakeMode<FSoundContainerMode_Random>();
			BoundSounds.SoundData = { MakeEntry(FirstWave), MakeEntry(SecondWave) };
			BoundSounds.ContainerData.InitializeAs<FSoundContainerPlaybackData>();
			BoundSounds.PlaybackMode = ESoundContainerPlaybackMode::Loop;
			FSubsonicParameterStore Store;
			FInstancedPropertyBag& Parameters = Store.GetParameters();
			Parameters.AddProperty("Sounds", EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
			Parameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			ASSERT_THAT(IsTrue(Parameters.SetValueStruct("Sounds", FConstStructView::Make(BoundSounds)) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueFloat("Level", -12.0f) == EPropertyBagResult::Success));

			// The action's own container plays one wave once. The binding on the whole container supplies the parameter's
			// entries, mode and playback mode in its place, and the level's own binding sets the level over it.
			FSubsonicResolveTestAction Action;
			Action.Sounds.SoundData = { MakeEntry(MakeWave()) };
			Action.AddPropertyBinding("Level", "Sounds.ContainerData.Volume");
			Action.AddPropertyBinding("Sounds", "Sounds");

			Core::FExecutorContext Context;
			Context.ParameterStores.Add(&Store);
			Context.ActionScriptStruct = FSubsonicResolveTestAction::StaticStruct();
			const FSoundContainer Sounds = Action.ResolveSounds(Context);
			ASSERT_THAT(AreEqual(2, Sounds.SoundData.Num()));
			ASSERT_THAT(IsTrue(Sounds.SoundData[0].SoundWave.Get() == FirstWave));
			ASSERT_THAT(IsTrue(Sounds.SoundData[1].SoundWave.Get() == SecondWave));
			ASSERT_THAT(IsTrue(Sounds.IsMode<FSoundContainerMode_Random>()));
			ASSERT_THAT(IsTrue(Sounds.PlaybackMode == ESoundContainerPlaybackMode::Loop));
			const FSoundContainerPlaybackData* Shared = Sounds.ContainerData.GetPtr<FSoundContainerPlaybackData>();
			ASSERT_THAT(IsNotNull(Shared));
			ASSERT_THAT(IsNear(-12.0f, Shared->Volume, UE_KINDA_SMALL_NUMBER));
		}

		TEST_METHOD(ATopLevelFieldReadsEveryParameterTheBindingGateLetsDriveIt)
		{
			using namespace Core::BindingUtils;

			// A parameter of the other real width for each real field, an object for the soft wave, and an integer of the
			// other width for the integer field.
			USoundWave* Wave = NewObject<USoundWave>(GetTransientPackage());
			FSubsonicParameterStore Store;
			FInstancedPropertyBag& Parameters = Store.GetParameters();
			Parameters.AddProperty("Double", EPropertyBagPropertyType::Double);
			Parameters.AddProperty("Float", EPropertyBagPropertyType::Float);
			Parameters.AddProperty("Object", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			Parameters.AddProperty("Int64", EPropertyBagPropertyType::Int64);
			ASSERT_THAT(IsTrue(Parameters.SetValueDouble("Double", -6.5) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueFloat("Float", 0.25f) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueObject("Object", Wave) == EPropertyBagResult::Success));
			ASSERT_THAT(IsTrue(Parameters.SetValueInt64("Int64", 7) == EPropertyBagResult::Success));

			FSubsonicTopLevelReadTestAction Action;
			Action.Level = 1.0f;
			Action.Precise = 1.0;
			Action.Count = 1;
			const TPair<FName, FName> Bindings[] = { { "Double", "Level" }, { "Float", "Precise" }, { "Object", "Wave" }, { "Int64", "Count" } };
			for (const TPair<FName, FName>& Binding : Bindings)
			{
				Action.AddPropertyBinding(Binding.Key, Binding.Value);
			}

			// The gate lets every pair but the integers bind, as the binding menu, seeding and stale detection see them.
			for (const TPair<FName, FName>& Binding : Bindings)
			{
				const FPropertyBagPropertyDesc* Desc = Store.FindPropertyDescByName(Binding.Key);
				const FProperty* Field = FSubsonicTopLevelReadTestAction::StaticStruct()->FindPropertyByName(Binding.Value);
				ASSERT_THAT(IsTrue(Desc && Desc->CachedProperty && Field));
				CA_ASSUME(Desc && Field);
				ASSERT_THAT(AreEqual(Binding.Key != FName("Int64"), ArePropertiesBindingCompatible(Desc->CachedProperty, Field)));
			}

			// The read takes the same pairs, converted, as it does for a field nested in a UStruct, and leaves the integer
			// its authored value.
			Core::FExecutorContext Context;
			Context.ParameterStores.Add(&Store);
			Context.ActionScriptStruct = FSubsonicTopLevelReadTestAction::StaticStruct();
			ASSERT_THAT(IsNear(-6.5f, Action.Resolve<float>(Context, "Level"), UE_KINDA_SMALL_NUMBER));
			ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(0.25, Action.Resolve<double>(Context, "Precise"))));
			ASSERT_THAT(IsTrue(Action.Resolve<TSoftObjectPtr<USoundWave>>(Context, "Wave").Get() == Wave));
			ASSERT_THAT(AreEqual(1, Action.Resolve<int32>(Context, "Count")));
		}

		TEST_METHOD(AFixedSizeArrayFieldTakesNoBinding)
		{
			using namespace Core::BindingUtils;

			// One object parameter, which holds one value, offered to fields that each hold two.
			USoundWave* Wave = NewObject<USoundWave>(GetTransientPackage());
			FSubsonicParameterStore Store;
			FInstancedPropertyBag& Parameters = Store.GetParameters();
			Parameters.AddProperty("Object", EPropertyBagPropertyType::Object, USoundWave::StaticClass());
			ASSERT_THAT(IsTrue(Parameters.SetValueObject("Object", Wave) == EPropertyBagResult::Success));
			const FPropertyBagPropertyDesc* Desc = Store.FindPropertyDescByName("Object");
			ASSERT_THAT(IsTrue(Desc && Desc->CachedProperty));
			CA_ASSUME(Desc && Desc->CachedProperty);
			const void* ParameterAddress = Desc->CachedProperty->ContainerPtrToValuePtr<const void>(Store.GetConstParameters().GetValue().GetMemory());

			Core::FExecutorContext Context;
			Context.ParameterStores.Add(&Store);
			Context.ActionScriptStruct = FSubsonicTopLevelReadTestAction::StaticStruct();

			FSubsonicTopLevelReadTestAction Action;
			ASSERT_THAT(IsTrue(Action.Waves[0] == nullptr && Action.Waves[1] == nullptr && Action.SoftWaves[0].IsNull() && Action.SoftWaves[1].IsNull()));

			for (const FName FieldName : { FName("Waves"), FName("SoftWaves") })
			{
				const FProperty* Field = FSubsonicTopLevelReadTestAction::StaticStruct()->FindPropertyByName(FieldName);
				ASSERT_THAT(IsTrue(Field && Field->ArrayDim == 2));
				CA_ASSUME(Field);
				void* FieldAddress = Field->ContainerPtrToValuePtr<void>(&Action);

				// The gate refuses the pair, so the binding menu, seeding and stale detection leave the field alone, and
				// neither the conversion nor the runtime read copies the one value over the field's two.
				ASSERT_THAT(IsFalse(ArePropertiesBindingCompatible(Desc->CachedProperty, Field)));
				ASSERT_THAT(IsFalse(CopyCompatibleValue(Desc->CachedProperty, ParameterAddress, Field, FieldAddress)));
				ASSERT_THAT(IsFalse(CopyBoundParameter(Context, "Object", *Field, FieldAddress)));
			}

			// Nor does a pointer read take one as a single value.
			ASSERT_THAT(IsFalse(IsPropertyCompatibleWithType<TObjectPtr<USoundWave>>(FSubsonicTopLevelReadTestAction::StaticStruct()->FindPropertyByName("Waves"))));
			ASSERT_THAT(IsFalse(IsPropertyCompatibleWithType<TSoftObjectPtr<USoundWave>>(FSubsonicTopLevelReadTestAction::StaticStruct()->FindPropertyByName("SoftWaves"))));
			ASSERT_THAT(IsTrue(Action.Waves[0] == nullptr && Action.Waves[1] == nullptr && Action.SoftWaves[0].IsNull() && Action.SoftWaves[1].IsNull()));
		}

		TEST_METHOD(TwoRenamedParametersBothRebindToTheNameTheyShare)
		{
			using namespace GeneratorSourceActionsTestPrivate;
			using namespace Core::BindingUtils;

			const FName EventName = "TestEvent";
			USubsonicEventCollection* Collection = MakeCollectionWithPlaySources({ EventName });
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FActionHandle ActionHandle{ .Event = { .Collection = Collection->GetHandle(), .EventName = EventName }, .Index = 0 };

			// Two collection parameters, each driving a nested value, replaced by one that can take both.
			const FName VolumePath = "Context.Sound.Container.ContainerData.Volume";
			const FName AttackPath = "Context.Sound.Container.SoundData[0].EntryData.AttackTime";
			FInstancedPropertyBag& CollectionParameters = Definition.GetMutableParameters().GetParameters();
			CollectionParameters.AddProperty("Level", EPropertyBagPropertyType::Float);
			CollectionParameters.AddProperty("Fade", EPropertyBagPropertyType::Float);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Level", VolumePath);
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Fade", AttackPath);
			CollectionParameters.RemovePropertyByName("Level");
			CollectionParameters.RemovePropertyByName("Fade");
			CollectionParameters.AddProperty("Gain", EPropertyBagPropertyType::Float);

			// The targets are found before either binding moves, so the second is not lost to the first.
			FOnStaleBindingsDetected& OnStaleBindingsDetected = Definition.GetOnStaleBindingsDetectedDelegate();
			const FDelegateHandle RebindHandle = OnStaleBindingsDetected.AddLambda([](const FStaleBindingsMap&, EStaleBindingResponse& OutResponse)
			{
				OutResponse = EStaleBindingResponse::Rebind;
			});
			Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */);
			OnStaleBindingsDetected.Remove(RebindHandle);

			const Core::FSubsonicEventActionDefinition* Rebound = Definition.FindAction(ActionHandle);
			ASSERT_THAT(IsNotNull(Rebound));
			ASSERT_THAT(AreEqual(FName("Gain"), Rebound->GetAction().Get().GetBoundParameterForProperty(VolumePath)));
			ASSERT_THAT(AreEqual(FName("Gain"), Rebound->GetAction().Get().GetBoundParameterForProperty(AttackPath)));
		}

		TEST_METHOD(APickAtItsMaxCountLoadsNothingInEitherMode)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A pick plays only through a generator source on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			// A wave nothing has loaded, for a binding to supply.
			FSoftObjectPath UnloadedPath;
			for (const TCHAR* Path : { TEXT("/Engine/EditorSounds/GamePreview/EjectFromPlayer.EjectFromPlayer"), TEXT("/Engine/EditorSounds/GamePreview/PossessPlayer.PossessPlayer"), TEXT("/Engine/EditorSounds/GamePreview/EndSimulate.EndSimulate") })
			{
				if (!FSoftObjectPath(Path).ResolveObject())
				{
					UnloadedPath = FSoftObjectPath(Path);
					break;
				}
			}
			if (UnloadedPath.IsNull())
			{
				TestRunner->AddWarning(TEXT("Every wave this test could supply is loaded already; skipping."));
				return;
			}

			// A container of one wave that plays once, one at a time, whose wave a binding can replace, in Single mode and as a
			// selector: the container holds exact SoundWaves only, so either mode knows its limit before a pick loads.
			USoundWave* Wave = LoadObject<USoundWave>(nullptr, TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing"));
			ASSERT_THAT(IsNotNull(Wave));
			for (const bool bIsSelector : { false, true })
			{
				const FName EventName = "TestEvent";
				const FName SourceName = bIsSelector ? "SelectorMaxCountSource" : "SingleMaxCountSource";
				USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
				Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
				Definition.AddEvent(EventName);
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
				ASSERT_THAT(IsNotNull(ActionDefinition));
				CA_ASSUME(ActionDefinition);
				FActionStruct PlayAction = MakePlayAction(Wave);
				FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
				Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), SourceName);
				if (bIsSelector)
				{
					Play.Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
				}
				GetSounds(Play.Context).LoadBehavior = ESoundContainerLoadBehavior::OnExecution;
				Play.MaxCount = 1;
				Play.AddPropertyBinding("Wave", FSubsonicEventAction_GeneratorSourcePlay::MakeSoundPropertyPath(0));
				ActionDefinition->SetAction(MoveTemp(PlayAction));
				Definition.SyncAudioHandles();

				// The event's Public Wave, whose default is the authored wave, takes the wave an execution passes.
				Core::FSubsonicEvent* Event = Definition.FindMutableEvent({ .Collection = Collection->GetHandle(), .EventName = EventName });
				ASSERT_THAT(IsNotNull(Event));
				CA_ASSUME(Event);
				FSubsonicParameterStore& EventParameters = GetEventParameters(*Event);
				EventParameters.GetParameters().AddProperty("Wave", EPropertyBagPropertyType::SoftObject, USoundWave::StaticClass());
				ASSERT_THAT(IsTrue(EventParameters.GetParameters().SetValueSoftPath("Wave", FSoftObjectPath(Wave)) == EPropertyBagResult::Success));
				EventParameters.SetMemberAccess("Wave", ESubsonicMemberAccess::Public);

				FActorTestSpawner Spawner;
				FExecutorHost Host;
				ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
				const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
				USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
				ASSERT_THAT(IsNotNull(DataStore));
				CA_ASSUME(DataStore);

				// The authored wave plays and fills the name.
				Host.GetExecutor()->ExecuteEvent(EventName, FSubsonicParameterStore());
				if (DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName) != 1)
				{
					TestRunner->AddWarning(TEXT("The audio device started no generator source for Play Source; skipping."));
					return;
				}

				// At its Max Count, the name refuses the bound wave without loading it.
				FSubsonicParameterStore Parameters;
				Parameters.GetParameters().AddProperty("Wave", EPropertyBagPropertyType::SoftObject, USoundWave::StaticClass());
				ASSERT_THAT(IsTrue(Parameters.GetParameters().SetValueSoftPath("Wave", UnloadedPath) == EPropertyBagResult::Success));
				TestRunner->AddExpectedMessagePlain(FString::Printf(TEXT("'%s': 1 of its sounds are playing, which is its Max Count"), *SourceName.ToString()), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
				Host.GetExecutor()->ExecuteEvent(EventName, Parameters);
				ASSERT_THAT(IsNull(UnloadedPath.ResolveObject()));
				ASSERT_THAT(AreEqual(1, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
			}
		}

		TEST_METHOD(TheMetaSoundKindPlaysAMetaSoundSourceAndNothingForAPatchYet)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A play reaches a generator source only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			UMetaSoundSource* MetaSound = MakeSourceMetaSound(/*bIsOneShot*/ false);
			UMetaSoundPatch* Patch = MakePatch(/*bDeclaresSource*/ true, /*bDeclaresOutputFormat*/ true);
			ASSERT_THAT(IsNotNull(MetaSound));
			ASSERT_THAT(IsNotNull(Patch));
			CA_ASSUME(MetaSound);

			// A MetaSound Source and a patch that declares UE.Source and an output format, each the MetaSound of a Play Source
			// of its own.
			const FName SourceName = "MetaSoundSource";
			const FName PatchSourceName = "MetaSoundPatchSource";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const auto AddPlay = [Collection, &Definition](const FName EventName, const FName HandleName, UObject* Asset)
			{
				Definition.AddEvent(EventName);
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
				if (!ActionDefinition)
				{
					return false;
				}

				FActionStruct PlayAction = MakeMetaSoundPlayAction(Asset);
				FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
				Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), HandleName);
				const bool bHoldsAsset = Play.Context.FindMetaSound() == Asset;
				ActionDefinition->SetAction(MoveTemp(PlayAction));
				return bHoldsAsset;
			};
			ASSERT_THAT(IsTrue(AddPlay("PlayMetaSound", SourceName, MetaSound)));
			ASSERT_THAT(IsTrue(AddPlay("PlayPatch", PatchSourceName, Patch)));
			Definition.SyncAudioHandles();

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			ASSERT_THAT(IsNotNull(DataStore));
			CA_ASSUME(DataStore);

			// The kind takes the patch, but no generator can be built from it yet: nothing plays, with a warning.
			TestRunner->AddExpectedMessagePlain(TEXT("which a Generator Source cannot play yet"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Host.GetExecutor()->ExecuteEvent("PlayPatch", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(0, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, PatchSourceName)));
			ASSERT_THAT(IsNull(DataStore->FindPlayingSound(ScopeKey, PatchSourceName)));

			// The MetaSound Source's play takes a mixer generator source, of a pool au.NumGeneratorSources sizes.
			const IConsoleVariable* GeneratorSources = IConsoleManager::Get().FindConsoleVariable(TEXT("au.NumGeneratorSources"));
			if (!GeneratorSources || GeneratorSources->GetInt() < 1)
			{
				TestRunner->AddWarning(TEXT("au.NumGeneratorSources leaves no generator source for the MetaSound Source to play on; skipping its play."));
				return;
			}

			// The MetaSound Source plays through its own generator once its resources are set up, as a loaded MetaSound's are.
			// It plays until stopped, so the name's Max Count, which counts only sounds that end on their own, leaves it out.
			MetaSound->InitResources();
			Host.GetExecutor()->ExecuteEvent("PlayMetaSound", FSubsonicParameterStore());
			ASSERT_THAT(IsTrue(DataStore->FindPlayingSound(ScopeKey, SourceName) == MetaSound));
			ASSERT_THAT(AreEqual(0, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
		}

		TEST_METHOD(StealStopsTheOldestSourcesToMakeRoom)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A play reaches a generator source only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			// Two events play the same wave once on one name under Steal: Fill at a Max Count of 2, and Steal at 1.
			USoundWave* Wave = LoadObject<USoundWave>(nullptr, TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing"));
			ASSERT_THAT(IsNotNull(Wave));
			const FName SourceName = "StealSource";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const auto AddStealPlay = [Collection, Wave, SourceName, &Definition](const FName EventName, const int32 MaxCount)
			{
				Definition.AddEvent(EventName);
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
				if (!ActionDefinition)
				{
					return false;
				}

				FActionStruct PlayAction = MakePlayAction(Wave);
				FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
				Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), SourceName);
				Play.TriggerMode = ESubsonicTriggerMode::Steal;
				Play.MaxCount = MaxCount;
				ActionDefinition->SetAction(MoveTemp(PlayAction));
				return true;
			};
			ASSERT_THAT(IsTrue(AddStealPlay("Fill", 2)));
			ASSERT_THAT(IsTrue(AddStealPlay("Steal", 1)));
			Definition.SyncAudioHandles();

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			ASSERT_THAT(IsNotNull(DataStore));
			CA_ASSUME(DataStore);

			// Two plays fill the name.
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			if (DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName) != 2)
			{
				TestRunner->AddWarning(TEXT("The audio device started fewer generator sources than Play Source asked for; skipping."));
				return;
			}

			// A third stops the oldest and plays, so two still play. A stopped source no longer counts while its release
			// plays out.
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(2, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));

			// A play at a Max Count of 1 stops both and plays. Limit would have stopped the older one and ignored the play,
			// leaving the newer one, and a play that stopped nothing would leave three.
			Host.GetExecutor()->ExecuteEvent("Steal", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(1, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
		}

		TEST_METHOD(ALimitBelowThePlayingCountStopsTheOldestSourcesBeforeItIgnoresThePlay)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A play reaches a generator source only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			// The three plays that fill the name each take a mixer generator source, of a pool au.NumGeneratorSources sizes.
			const IConsoleVariable* GeneratorSources = IConsoleManager::Get().FindConsoleVariable(TEXT("au.NumGeneratorSources"));
			if (!GeneratorSources || GeneratorSources->GetInt() < 3)
			{
				TestRunner->AddWarning(TEXT("au.NumGeneratorSources leaves fewer than the 3 generator sources this test plays; skipping."));
				return;
			}

			// Three events play a wave once on one name under Limit: FillPing and FillNoise at a Max Count of 3, and PlayOne at 1.
			// The newest sound is the only one of its wave, so the name's addressable sound tells which sound plays on.
			USoundWave* Ping = LoadObject<USoundWave>(nullptr, TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing"));
			USoundWave* Noise = LoadObject<USoundWave>(nullptr, TEXT("/Engine/EngineSounds/WhiteNoise.WhiteNoise"));
			ASSERT_THAT(IsTrue(Ping && Noise));
			const FName SourceName = "LimitSource";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const auto AddLimitPlay = [Collection, SourceName, &Definition](const FName EventName, USoundWave* Wave, const int32 MaxCount)
			{
				Definition.AddEvent(EventName);
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
				if (!ActionDefinition)
				{
					return false;
				}

				FActionStruct PlayAction = MakePlayAction(Wave);
				FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
				Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), SourceName);
				Play.TriggerMode = ESubsonicTriggerMode::Limit;
				Play.MaxCount = MaxCount;
				ActionDefinition->SetAction(MoveTemp(PlayAction));
				return true;
			};
			ASSERT_THAT(IsTrue(AddLimitPlay("FillPing", Ping, 3)));
			ASSERT_THAT(IsTrue(AddLimitPlay("FillNoise", Noise, 3)));
			ASSERT_THAT(IsTrue(AddLimitPlay("PlayOne", Ping, 1)));
			Definition.SyncAudioHandles();

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			ASSERT_THAT(IsNotNull(DataStore));
			CA_ASSUME(DataStore);

			// Three plays fill the name, the newest the noise. The pool holds them, so all three start.
			Host.GetExecutor()->ExecuteEvent("FillPing", FSubsonicParameterStore());
			Host.GetExecutor()->ExecuteEvent("FillPing", FSubsonicParameterStore());
			Host.GetExecutor()->ExecuteEvent("FillNoise", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(3, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
			ASSERT_THAT(IsTrue(DataStore->FindPlayingSound(ScopeKey, SourceName) == Noise));

			// A play at a Max Count of 1 stops the two oldest, so no more sources play than it allows, and then, at its Max
			// Count, plays nothing itself: the noise plays on, still the name's addressable sound.
			TestRunner->AddExpectedMessagePlain(TEXT("which is its Max Count"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Host.GetExecutor()->ExecuteEvent("PlayOne", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(1, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
			ASSERT_THAT(IsTrue(DataStore->FindPlayingSound(ScopeKey, SourceName) == Noise));
		}

		TEST_METHOD(AContainerWithNoWaveToPickStopsNoneOfTheNamesSourcesUnderLimit)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A play reaches a generator source only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			// The three plays that fill the name each take a mixer generator source, of a pool au.NumGeneratorSources sizes.
			const IConsoleVariable* GeneratorSources = IConsoleManager::Get().FindConsoleVariable(TEXT("au.NumGeneratorSources"));
			if (!GeneratorSources || GeneratorSources->GetInt() < 3)
			{
				TestRunner->AddWarning(TEXT("au.NumGeneratorSources leaves fewer than the 3 generator sources this test plays; skipping."));
				return;
			}

			// Two events play on one name under Limit: Fill plays a wave once at a Max Count of 3, and PlayNothing, whose Single
			// mode entry holds no wave, has a Max Count of 1.
			USoundWave* Ping = LoadObject<USoundWave>(nullptr, TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing"));
			ASSERT_THAT(IsNotNull(Ping));
			const FName SourceName = "NoWaveLimitSource";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const auto AddLimitPlay = [Collection, SourceName, &Definition](const FName EventName, USoundWave* Wave, const int32 MaxCount)
			{
				Definition.AddEvent(EventName);
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
				if (!ActionDefinition)
				{
					return false;
				}

				FActionStruct PlayAction = MakePlayAction(Wave);
				FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
				Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), SourceName);
				Play.TriggerMode = ESubsonicTriggerMode::Limit;
				Play.MaxCount = MaxCount;
				ActionDefinition->SetAction(MoveTemp(PlayAction));
				return true;
			};
			ASSERT_THAT(IsTrue(AddLimitPlay("Fill", Ping, 3)));
			ASSERT_THAT(IsTrue(AddLimitPlay("PlayNothing", nullptr, 1)));
			Definition.SyncAudioHandles();

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			ASSERT_THAT(IsNotNull(DataStore));
			CA_ASSUME(DataStore);

			// Three plays fill the name. The pool holds them, so all three start.
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			Host.GetExecutor()->ExecuteEvent("Fill", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(3, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));

			// If the container has no wave to pick, then the play starts nothing and stops nothing, since only a play that can
			// start brings the name within its Max Count: all three sources play on.
			Host.GetExecutor()->ExecuteEvent("PlayNothing", FSubsonicParameterStore());
			ASSERT_THAT(AreEqual(3, DataStore->ReleaseFinishedAndCountPlaying(ScopeKey, SourceName)));
		}

		TEST_METHOD(AMetaSoundAnExecutionPassesStaysThePlayingSoundThroughAGarbageCollection)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A play reaches a generator source only on an audio device, and a process run with -nosound has none.
			const FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			if (!DeviceManager || !DeviceManager->GetMainAudioDeviceHandle().IsValid())
			{
				TestRunner->AddWarning(TEXT("There is no audio device for Play Source to play on; skipping."));
				return;
			}

			// The play takes a mixer generator source, of a pool au.NumGeneratorSources sizes.
			const IConsoleVariable* GeneratorSources = IConsoleManager::Get().FindConsoleVariable(TEXT("au.NumGeneratorSources"));
			if (!GeneratorSources || GeneratorSources->GetInt() < 1)
			{
				TestRunner->AddWarning(TEXT("au.NumGeneratorSources leaves no generator source for the MetaSound Source to play on; skipping."));
				return;
			}

			// A Play Source in the MetaSound kind, holding none, whose MetaSound the event's Public MetaSound parameter drives.
			const FName EventName = "PlayPassedMetaSound";
			const FName SourceName = "PassedMetaSoundSource";
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage());
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.AddEvent(EventName);
			Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.AddAction({ .Collection = Collection->GetHandle(), .EventName = EventName });
			ASSERT_THAT(IsNotNull(ActionDefinition));
			CA_ASSUME(ActionDefinition);
			FActionStruct PlayAction = MakeMetaSoundPlayAction(nullptr);
			FSubsonicEventAction_GeneratorSourcePlay& Play = PlayAction.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>();
			Play.SetAudioHandleName(GET_MEMBER_NAME_CHECKED(FSubsonicEventAction_GeneratorSourcePlay, Handle), SourceName);
			Play.AddPropertyBinding("MetaSound", FSubsonicEventAction_GeneratorSourcePlay::MakeMetaSoundPropertyPath());
			ActionDefinition->SetAction(MoveTemp(PlayAction));
			Definition.SyncAudioHandles();

			Core::FSubsonicEvent* Event = Definition.FindMutableEvent({ .Collection = Collection->GetHandle(), .EventName = EventName });
			ASSERT_THAT(IsNotNull(Event));
			CA_ASSUME(Event);
			FSubsonicParameterStore& EventParameters = GetEventParameters(*Event);
			EventParameters.GetParameters().AddProperty("MetaSound", EPropertyBagPropertyType::Object, UMetaSoundSource::StaticClass());
			EventParameters.SetMemberAccess("MetaSound", ESubsonicMemberAccess::Public);

			FActorTestSpawner Spawner;
			FExecutorHost Host;
			ASSERT_THAT(IsTrue(Host.Start(*GetTransientPackage(), Spawner.GetWorld(), *Collection)));
			const Core::FExecutorScopeKey ScopeKey(Host.GetExecutor()->GetExecutor());
			USubsonicGeneratorSourceDataStore* DataStore = FindDeviceSubsystem<USubsonicGeneratorSourceDataStore>(ScopeKey);
			ASSERT_THAT(IsNotNull(DataStore));
			CA_ASSUME(DataStore);

			// A MetaSound Source that plays until stopped, which only the parameters the execution passes hold. The builder
			// makes it in the transient package without RF_Standalone, so a garbage collection frees it once nothing holds it.
			const TWeakObjectPtr<UMetaSoundSource> MetaSound = MakeSourceMetaSound(/*bIsOneShot*/ false);
			ASSERT_THAT(IsTrue(MetaSound.IsValid()));
			MetaSound->InitResources();
			{
				FSubsonicParameterStore Parameters;
				Parameters.GetParameters().AddProperty("MetaSound", EPropertyBagPropertyType::Object, UMetaSoundSource::StaticClass());
				ASSERT_THAT(IsTrue(Parameters.GetParameters().SetValueObject("MetaSound", MetaSound.Get()) == EPropertyBagResult::Success));
				Host.GetExecutor()->ExecuteEvent(EventName, Parameters);
			}
			ASSERT_THAT(IsTrue(DataStore->FindPlayingSound(ScopeKey, SourceName) == MetaSound.Get()));

			// If the MetaSound starts, then the executor keeps it, since the source holds it only weakly: it outlives the
			// collection and stays the name's playing sound, which bound input updates reach.
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			ASSERT_THAT(IsTrue(MetaSound.IsValid()));
			ASSERT_THAT(IsTrue(DataStore->FindPlayingSound(ScopeKey, SourceName) == MetaSound.Get()));
		}

		TEST_METHOD(AnEditDropsTheBindingsOfEntriesPastTheEnd)
		{
			using namespace GeneratorSourceActionsTestPrivate;

			// A selector of three waves, with bindings on the last entry, the first and a shared value.
			FActionStruct Action = MakePlayAction(nullptr);
			FGeneratorSourcePlayContext& Context = Action.GetMutable<FSubsonicEventAction_GeneratorSourcePlay>().Context;
			GetSounds(Context).SoundData = { MakeEntry(MakeWave()), MakeEntry(MakeWave()), MakeEntry(MakeWave()) };
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Random>());
			const FName LastAttackPath = "Context.Sound.Container.SoundData[2].EntryData.AttackTime";
			const FName FirstVolumePath = "Context.Sound.Container.SoundData[0].EntryData.Volume";
			const FName SharedVolumePath = "Context.Sound.Container.ContainerData.Volume";
			Action.GetMutable().AddPropertyBinding("Last", LastAttackPath);
			Action.GetMutable().AddPropertyBinding("First", FirstVolumePath);
			Action.GetMutable().AddPropertyBinding("Shared", SharedVolumePath);

			// An interactive edit leaves them all; a committed one after Single mode kept one entry drops the last's alone.
			Context.SetSoundMode(MakeMode<FSoundContainerMode_Single>());
			ASSERT_THAT(IsFalse(Action.GetMutable().OnPostEditChange(Core::FActionHandle(), true /* bInIsInteractive */, nullptr)));
			ASSERT_THAT(IsTrue(Action.GetMutable().OnPostEditChange(Core::FActionHandle(), false /* bInIsInteractive */, nullptr)));
			ASSERT_THAT(IsTrue(Action.Get().GetBoundParameterForProperty(LastAttackPath).IsNone()));
			ASSERT_THAT(AreEqual(FName("First"), Action.Get().GetBoundParameterForProperty(FirstVolumePath)));
			ASSERT_THAT(AreEqual(FName("Shared"), Action.Get().GetBoundParameterForProperty(SharedVolumePath)));

			// Nothing left to drop, a further edit reports no change.
			ASSERT_THAT(IsFalse(Action.GetMutable().OnPostEditChange(Core::FActionHandle(), false /* bInIsInteractive */, nullptr)));
		}
#endif // WITH_EDITOR
	};
} // namespace UE::Subsonic::Test
