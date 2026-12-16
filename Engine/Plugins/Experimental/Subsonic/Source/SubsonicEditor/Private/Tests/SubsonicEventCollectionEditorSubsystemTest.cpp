// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetToolsModule.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "CQTest.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "IAssetTools.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "ObjectTools.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "SubsonicSoundContainer.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/InstancedStruct.h"
#include "SubsonicAudioHandleTypes.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "Tests/SubsonicEditorTestTransactions.h"
#include "UObject/Package.h"


namespace UE::Subsonic::Editor::Test
{
	namespace EventCollectionEditorSubsystemTestPrivate
	{
		const FName HitEventName = "Hit";
		const FName ImpactEventName = "Impact";
		const FName PlayEventName = "Play";
		const FName FootstepsName = "Footsteps";
		const FName PermissionOwner = "SubsonicEventCollectionEditorSubsystemTest";
		const TCHAR* TestFolder = TEXT("/Game/SubsonicEventCollectionEditorSubsystemTest");

		// Transactional, as the editor makes every collection it opens; Modify records nothing without it.
		USubsonicEventCollection* MakeCollection()
		{
			return NewObject<USubsonicEventCollection>(GetTransientPackage(), NAME_None, RF_Transactional);
		}

		FString MakeAssetName()
		{
			return FString::Printf(TEXT("SSC_Test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
		}

		// Most standard actions, and some of the structs they hold, are private to SubsonicEngine, so they are found by path.
		UScriptStruct* FindEngineStruct(const TCHAR* StructName)
		{
			return FindObject<UScriptStruct>(nullptr, *FString::Printf(TEXT("/Script/SubsonicEngine.%s"), StructName));
		}

		// A selection on Collection's EventName: its row, or its action at ActionIndex.
		Core::FActionHandle MakeSelection(const USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex = INDEX_NONE)
		{
			return { .Event = { .Collection = Collection.GetHandle(), .EventName = EventName }, .Index = ActionIndex };
		}

		const FSubsonicEventDescription* FindEvent(const FSubsonicEventCollectionDescription& Description, FName EventName)
		{
			return Description.Events.FindByPredicate([EventName](const FSubsonicEventDescription& Event) { return Event.Name == EventName; });
		}

		// RaiseScriptError only reports from inside a script frame, which a direct C++ call doesn't have.
		FString CaptureRaisedError(TFunction<void()>&& Call)
		{
			FScopedScriptExceptionCapture Capture;
			FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
			return Capture.GetCapturedMessage();
		}

		// Each expected pattern must match only its own error; a pattern that matches two errors claims both log lines.
		FString CaptureError(FAutomationTestBase& TestRunner, const FString& Expected, TFunction<void()>&& Call)
		{
			TestRunner.AddExpectedMessagePlain(Expected, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			return CaptureRaisedError(MoveTemp(Call));
		}
	} // namespace EventCollectionEditorSubsystemTestPrivate

	TEST_CLASS_WITH_FLAGS(EventCollectionEditorSubsystemTest, "Audio.Subsonic.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		USubsonicEventCollectionEditorSubsystem* Subsystem = nullptr;
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;

		BEFORE_EACH()
		{
			ASSERT_THAT(IsNotNull(GEditor));
			Subsystem = GEditor->GetEditorSubsystem<USubsonicEventCollectionEditorSubsystem>();
			ASSERT_THAT(IsNotNull(Subsystem));
			TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
		}

		AFTER_EACH()
		{
			TransactionBuffer.Reset();
		}

		TEST_METHOD(CreateEventCollectionMakesAnEmptyAssetAndRefusesAnExistingOne)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			const FString AssetName = MakeAssetName();
			USubsonicEventCollection* Collection = Subsystem->CreateEventCollection(TestFolder, AssetName);
			ASSERT_THAT(IsNotNull(Collection));
			ON_SCOPE_EXIT
			{
				ObjectTools::DeleteObjectsUnchecked({ Collection });
			};

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			ASSERT_THAT(IsTrue(Description.Asset.Contains(AssetName)));
			ASSERT_THAT(IsTrue(Description.Events.IsEmpty()));

			const FString Error = CaptureError(*TestRunner, TEXT("already exists"), [this, &AssetName]()
			{
				Subsystem->CreateEventCollection(TestFolder, AssetName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("already exists"))));
		}

		TEST_METHOD(ReadOnlyCollectionCanBeDescribedButNotEdited)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = Subsystem->CreateEventCollection(TestFolder, MakeAssetName());
			ASSERT_THAT(IsNotNull(Collection));
			Subsystem->AddEvent(Collection, PlayEventName);

			IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
			AssetTools.GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, TestFolder);
			ON_SCOPE_EXIT
			{
				AssetTools.GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
				ObjectTools::DeleteObjectsUnchecked({ Collection });
			};

			const FString Error = CaptureError(*TestRunner, TEXT("is read-only"), [this, Collection]() { Subsystem->AddEvent(Collection, HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("is read-only"))));
			ASSERT_THAT(AreEqual(1, Subsystem->DescribeEventCollection(Collection).Events.Num()));
		}

		TEST_METHOD(EventAddRenameRemoveAreOneUndoableTransactionEach)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			Subsystem->AddEvent(Collection, HitEventName);
			Subsystem->RenameEvent(Collection, HitEventName, ImpactEventName);
			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			ASSERT_THAT(AreEqual(1, Description.Events.Num()));
			ASSERT_THAT(AreEqual(ImpactEventName, Description.Events[0].Name));
			ASSERT_THAT(IsTrue(Description.Events[0].bIsPublic));

			Subsystem->RemoveEvent(Collection, ImpactEventName);
			ASSERT_THAT(IsTrue(Subsystem->DescribeEventCollection(Collection).Events.IsEmpty()));
			ASSERT_THAT(AreEqual(TransactionCount + 3, TransactionBuffer->GetUndoableTransactionCount()));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			Description = Subsystem->DescribeEventCollection(Collection);
			ASSERT_THAT(IsNotNull(FindEvent(Description, ImpactEventName)));
		}

		TEST_METHOD(EventEditsRefuseNoneDuplicateAndMissingNames)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, HitEventName);
			Subsystem->AddEvent(Collection, ImpactEventName);

			FString Error = CaptureError(*TestRunner, TEXT("EventName must not be None"), [this, Collection]() { Subsystem->AddEvent(Collection, NAME_None); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("EventName must not be None"))));

			Error = CaptureError(*TestRunner, TEXT("already has an event 'Hit'"), [this, Collection]() { Subsystem->AddEvent(Collection, HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("already has an event 'Hit'"))));

			Error = CaptureError(*TestRunner, TEXT("already has an event 'Impact'"), [this, Collection]() { Subsystem->RenameEvent(Collection, HitEventName, ImpactEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("already has an event 'Impact'"))));

			Error = CaptureError(*TestRunner, TEXT("has no event 'Missing'"), [this, Collection]() { Subsystem->RemoveEvent(Collection, "Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing'"))));

			Error = CaptureError(*TestRunner, TEXT("Collection must not be null"), [this]() { Subsystem->AddEvent(nullptr, HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("Collection must not be null"))));
		}

		TEST_METHOD(EventAccessAndDescriptionAreSetOnLocalEvents)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Collection->GetMutableDefinition().SetAutoAudition(PlayEventName, true);

			Subsystem->SetEventPublic(Collection, PlayEventName, false);
			Subsystem->SetEventDescription(Collection, PlayEventName, INVTEXT("Starts the loop"));

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->bIsPublic));
			ASSERT_THAT(AreEqual(FString(TEXT("Starts the loop")), Play->Description.ToString()));
			ASSERT_THAT(IsFalse(Collection->GetDefinition().GetAutoAudition(PlayEventName)));
		}

		TEST_METHOD(InheritedEventIsReadOnlyUntilOverridden)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, PlayEventName);
			Subsystem->AddAction(Parent, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			USubsonicEventCollection* Child = MakeCollection();
			Child->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));

			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(AreEqual(1, Description.Parents.Num()));
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->bIsInherited));
			ASSERT_THAT(IsFalse(Play->InheritedFrom.IsEmpty()));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));

			// Both calls raise the same inherited-event error.
			TestRunner->AddExpectedMessagePlain(TEXT("call OverrideInheritedEvent to edit it"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
			FString Error = CaptureRaisedError([this, Child]()
			{
				Subsystem->AddAction(Child, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("is inherited from"))));

			Error = CaptureRaisedError([this, Child]() { Subsystem->AddEvent(Child, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("is inherited from"))));

			Subsystem->OverrideInheritedEvent(Child, PlayEventName);
			Subsystem->AddAction(Child, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Description = Subsystem->DescribeEventCollection(Child);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->bIsInherited));
			ASSERT_THAT(IsTrue(Play->bIsOverridden));
			ASSERT_THAT(AreEqual(2, Play->Actions.Num()));

			const FSubsonicEventCollectionDescription ParentDescription = Subsystem->DescribeEventCollection(Parent);
			const FSubsonicEventDescription* ParentPlay = FindEvent(ParentDescription, PlayEventName);
			ASSERT_THAT(IsNotNull(ParentPlay));
			ASSERT_THAT(AreEqual(1, ParentPlay->Actions.Num()));

			Subsystem->RemoveEvent(Child, PlayEventName);
			Description = Subsystem->DescribeEventCollection(Child);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->bIsInherited));
		}

		TEST_METHOD(ActionsAddMoveEnableAndRemoveByIndex)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddEvent(Collection, HitEventName);

			ASSERT_THAT(AreEqual(0, Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct())));
			ASSERT_THAT(AreEqual(0, Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), 0)));

			Subsystem->MoveAction(Collection, PlayEventName, 0, PlayEventName, 1);
			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(2, Play->Actions.Num()));
			ASSERT_THAT(IsTrue(Play->Actions[0].Type == FSubsonicEventAction_GeneratorSourcePlay::StaticStruct()));
			ASSERT_THAT(IsTrue(Play->Actions[1].Type == FSubsonicEventAction_GeneratorSourceStop::StaticStruct()));

			FString Error = CaptureError(*TestRunner, TEXT("TargetIndex 2 is out of range"), [this, Collection]() { Subsystem->MoveAction(Collection, PlayEventName, 0, PlayEventName, 2); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("it must be from 0 to 1"))));

			Subsystem->MoveAction(Collection, PlayEventName, 1, HitEventName, 0);
			Subsystem->SetActionEnabled(Collection, PlayEventName, 0, false);
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			const FSubsonicEventDescription* Hit = FindEvent(Description, HitEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsNotNull(Hit));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));
			ASSERT_THAT(IsFalse(Play->Actions[0].bIsEnabled));
			ASSERT_THAT(AreEqual(1, Hit->Actions.Num()));

			Error = CaptureError(*TestRunner, TEXT("ActionIndex 3 is out of range"), [this, Collection]() { Subsystem->RemoveAction(Collection, PlayEventName, 3); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("for event 'Play'; it must be from 0 to 0"))));

			Subsystem->RemoveAction(Collection, PlayEventName, 0);
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->Actions.IsEmpty()));
		}

		TEST_METHOD(AddActionOffersOnlyTheAddActionMenuTypes)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			const TArray<FSubsonicActionTypeDescription> ActionTypes = Subsystem->GetActionTypes();
			const FSubsonicActionTypeDescription* PlaySource = ActionTypes.FindByPredicate([](const FSubsonicActionTypeDescription& ActionType)
			{
				return ActionType.Type == FSubsonicEventAction_GeneratorSourcePlay::StaticStruct();
			});
			ASSERT_THAT(IsNotNull(PlaySource));
			ASSERT_THAT(AreEqual(FString(TEXT("Play Source")), PlaySource->DisplayName.ToString()));
			ASSERT_THAT(AreEqual(FString(TEXT("Generator Source")), PlaySource->Category));
			ASSERT_THAT(IsFalse(ActionTypes.ContainsByPredicate([](const FSubsonicActionTypeDescription& ActionType)
			{
				return ActionType.Type == Core::FSubsonicEventActionBase::StaticStruct();
			})));

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);

			FString Error = CaptureError(*TestRunner, TEXT("can't be added to an event"), [this, Collection]()
			{
				Subsystem->AddAction(Collection, PlayEventName, Core::FSubsonicEventActionBase::StaticStruct());
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("can't be added to an event"))));

			Error = CaptureError(*TestRunner, TEXT("is not a Subsonic action type"), [this, Collection]()
			{
				Subsystem->AddAction(Collection, PlayEventName, TBaseStructure<FVector>::Get());
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("is not a Subsonic action type"))));

			Error = CaptureError(*TestRunner, TEXT("InsertIndex 2 is out of range"), [this, Collection]()
			{
				Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), 2);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("or -1 to append"))));
		}

		TEST_METHOD(SetActionPropertyImportsTextAndRefusesBadPathsAndValues)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			UScriptStruct* SoundPlay = FindEngineStruct(TEXT("SubsonicEventAction_ActiveSoundPlay"));
			ASSERT_THAT(IsNotNull(SoundPlay));

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, SoundPlay);

			Subsystem->SetActionProperty(Collection, PlayEventName, 0, "MaxCount", TEXT("2"));
			const FInstancedStruct Action = Subsystem->GetAction(Collection, PlayEventName, 0);
			const FSubsonicEventAction_GeneratorSourcePlay* PlayAction = Action.GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(PlayAction));
			ASSERT_THAT(AreEqual(2, PlayAction->MaxCount));

			FString Error = CaptureError(*TestRunner, TEXT("'MaxCount' must be at least 1"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "MaxCount", TEXT("0"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("must be at least 1"))));

			Error = CaptureError(*TestRunner, TEXT("is an audio handle"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Handle", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("set it with SetActionAudioHandle"))));

			Error = CaptureError(*TestRunner, TEXT("has no editable property 'Missing'"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Missing", TEXT("1"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("its editable properties are"))));

			Error = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.Mode' changes which sound plays"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.Mode", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("SetMetaSound sets a Play Source's or Play Sound's MetaSound, SetContainerSound its Single mode wave"))));

			Error = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.SoundData' changes which sound plays"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 1, "Context.Sound.Container.SoundData", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("changes which sound plays"))));

			Error = CaptureError(*TestRunner, TEXT("is not a valid"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 1, "TriggerMode", TEXT("NotAMode"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("'NotAMode'"))));
		}

		TEST_METHOD(DescribeExportsZeroValuedActionProperties)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->SetActionProperty(Collection, PlayEventName, 0, "TriggerMode", TEXT("Steal"));

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));
			const FString* TriggerMode = Play->Actions[0].Properties.Find("TriggerMode");
			ASSERT_THAT(IsNotNull(TriggerMode));
			ASSERT_THAT(AreEqual(FString(TEXT("Steal")), *TriggerMode));
		}

		TEST_METHOD(SetActionPropertySetsNestedPlaybackValues)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			Subsystem->SetActionProperty(Collection, PlayEventName, 0, "MaxCount", TEXT("8"));
			Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[0].EntryData.Volume", TEXT("-6.0"));

			const FInstancedStruct Action = Subsystem->GetAction(Collection, PlayEventName, 0);
			const FSubsonicEventAction_GeneratorSourcePlay* PlayAction = Action.GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(PlayAction));
			ASSERT_THAT(AreEqual(8, PlayAction->MaxCount));
			const FSoundContainer* Sounds = PlayAction->Context.FindSounds();
			ASSERT_THAT(IsNotNull(Sounds));
			ASSERT_THAT(AreEqual(1, Sounds->SoundData.Num()));
			const FSoundContainerEntryPlaybackData* EntryPlayback = Sounds->SoundData[0].EntryData.GetPtr<FSoundContainerEntryPlaybackData>();
			ASSERT_THAT(IsNotNull(EntryPlayback));
			ASSERT_THAT(IsNear(-6.0f, EntryPlayback->Volume, UE_KINDA_SMALL_NUMBER));

			const FString Error = CaptureError(*TestRunner, TEXT("must be at least 0"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[0].EntryData.AttackTime", TEXT("-1"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("AttackTime' must be at least 0"))));
		}

		TEST_METHOD(SetActionPropertyKeepsArrayElementsToTheirBaseType)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			UScriptStruct* SoundModify = FindEngineStruct(TEXT("SubsonicEventAction_ActiveSoundModify"));
			ASSERT_THAT(IsNotNull(SoundModify));

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, SoundModify);

			// The element's base type is metadata on the array, not on its elements.
			const FString Error = CaptureError(*TestRunner, TEXT("'Modifiers[0]' must hold a"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Modifiers", TEXT("(/Script/CoreUObject.Vector(X=1.000000,Y=2.000000,Z=3.000000))"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("not a Vector"))));
		}

		TEST_METHOD(SetContainerSoundSetsOnlyContainerConsumersAndPlayableSounds)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			// The sound guard finds these by path, so a rename must fail here rather than let sound edits through.
			ASSERT_THAT(IsNotNull(FindEngineStruct(TEXT("GeneratorSourceContext"))));
			ASSERT_THAT(IsNotNull(FindEngineStruct(TEXT("GeneratorSourcePlayContext"))));

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			USoundWave* Sound = NewObject<USoundWave>(GetTransientPackage());
			Subsystem->SetContainerSound(Collection, PlayEventName, 0, Sound);
			const FInstancedStruct Action = Subsystem->GetAction(Collection, PlayEventName, 0);
			const FSubsonicEventAction_GeneratorSourcePlay* PlayAction = Action.GetPtr<FSubsonicEventAction_GeneratorSourcePlay>();
			ASSERT_THAT(IsNotNull(PlayAction));
			const FSoundContainer* Sounds = PlayAction->Context.FindSounds();
			ASSERT_THAT(IsNotNull(Sounds));
			ASSERT_THAT(AreEqual(1, Sounds->SoundData.Num()));
			ASSERT_THAT(IsTrue(Sounds->SoundData[0].SoundWave.Get() == Sound));

			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->SetContainerSound(Collection, PlayEventName, 0, Sound);
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));

			FString Error = CaptureError(*TestRunner, TEXT("which plays no sounds of its own"), [this, Collection, Sound]()
			{
				Subsystem->SetContainerSound(Collection, PlayEventName, 1, Sound);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("action 1 of event 'Play' is a Stop Source"))));

			USoundWaveProcedural* ProceduralSound = NewObject<USoundWaveProcedural>(GetTransientPackage());
			Error = CaptureError(*TestRunner, TEXT("which a Play Source can't play"), [this, Collection, ProceduralSound]()
			{
				Subsystem->SetContainerSound(Collection, PlayEventName, 0, ProceduralSound);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("use a SoundWave whose class is exactly SoundWave"))));
		}

		TEST_METHOD(SetActionPropertyRefusesAPathUnderABinding)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			const Core::FActionHandle ActionHandle { .Event = { .Collection = Collection->GetHandle(), .EventName = PlayEventName }, .Index = 0 };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Collection->GetMutableDefinition().FindMutableAction(ActionHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Gain", "Context.SourceParameters");

			const FString Error = CaptureError(*TestRunner, TEXT("is bound to parameter 'Gain'"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.SourceParameters.Volume", TEXT("0.5"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("(at 'Context.SourceParameters')"))));
		}

		TEST_METHOD(SetActionPropertyRefusesAnEntryValueWhileItsWaveIsBound)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			// A binding supplies the first entry's wave, which holds the entry's values at their defaults.
			const Core::FActionHandle ActionHandle { .Event = { .Collection = Collection->GetHandle(), .EventName = PlayEventName }, .Index = 0 };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Collection->GetMutableDefinition().FindMutableAction(ActionHandle);
			ASSERT_THAT(IsNotNull(ActionDefinition));
			ActionDefinition->GetMutableActionBase()->AddPropertyBinding("Wave", "Context.Sound.Container.SoundData[0].SoundWave");

			const FString Error = CaptureError(*TestRunner, TEXT("stays at its default while the entry's wave is bound to parameter 'Wave'"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[0].EntryData.Volume", TEXT("-6.0"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("(at 'Context.Sound.Container.SoundData[0].SoundWave')"))));
		}

		TEST_METHOD(SetActionReplacesTheActionWithAnotherType)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			// Constructed through reflection: the action's virtuals are not exported, so a typed instance would not link.
			FInstancedStruct StopAction;
			StopAction.InitializeAs(FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Core::FSubsonicEventActionBase* StopBase = reinterpret_cast<Core::FSubsonicEventActionBase*>(StopAction.GetMutableMemory());
			StopBase->SetAudioHandleName("Handle", FootstepsName);
			Subsystem->SetAction(Collection, PlayEventName, 0, StopAction);

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));
			ASSERT_THAT(IsTrue(Play->Actions[0].Type == FSubsonicEventAction_GeneratorSourceStop::StaticStruct()));
			ASSERT_THAT(AreEqual(1, Play->Actions[0].AudioHandles.Num()));
			ASSERT_THAT(AreEqual(FootstepsName, Play->Actions[0].AudioHandles[0].HandleName));
		}

		TEST_METHOD(SetActionAudioHandleCreatesSharesAndRefusesClashingNames)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddEvent(Collection, HitEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(2, Play->Actions.Num()));
			ASSERT_THAT(AreEqual(1, Play->Actions[0].AudioHandles.Num()));
			ASSERT_THAT(IsTrue(Play->Actions[0].AudioHandles[0].HandleName.IsNone()));
			UScriptStruct* SourceType = Play->Actions[0].AudioHandles[0].HandleType;
			ASSERT_THAT(IsNotNull(SourceType));

			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, FootstepsName.ToString());
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 1, FootstepsName.ToString());
			const TArray<FName> SourceNames = Subsystem->GetAudioHandleNames(Collection, SourceType);
			ASSERT_THAT(AreEqual(1, SourceNames.Num()));
			ASSERT_THAT(AreEqual(FootstepsName, SourceNames[0]));

			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(2, Play->Actions.Num()));
			ASSERT_THAT(AreEqual(1, Play->Actions[1].AudioHandles.Num()));
			ASSERT_THAT(AreEqual(FootstepsName, Play->Actions[1].AudioHandles[0].HandleName));

			// Events, parameters and audio objects share one namespace.
			const FString Error = CaptureError(*TestRunner, TEXT("can't name a"), [this, Collection]()
			{
				Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, HitEventName.ToString());
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("\"Hit\""))));

			const FString AddError = CaptureError(*TestRunner, TEXT("AddEvent: 'Footsteps' is already"), [this, Collection]()
			{
				Subsystem->AddEvent(Collection, FootstepsName);
			});
			ASSERT_THAT(IsTrue(AddError.Contains(TEXT("need different names"))));

			const FString RenameError = CaptureError(*TestRunner, TEXT("RenameEvent: 'Footsteps' is already"), [this, Collection]()
			{
				Subsystem->RenameEvent(Collection, HitEventName, FootstepsName);
			});
			ASSERT_THAT(IsTrue(RenameError.Contains(TEXT("'Footsteps' is already"))));

			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, TEXT(""));
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 1, TEXT(""));
			ASSERT_THAT(IsTrue(Subsystem->GetAudioHandleNames(Collection, SourceType).IsEmpty()));
		}

		TEST_METHOD(OverrideOfAPrivateEventStaysPrivate)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, PlayEventName);
			Subsystem->SetEventPublic(Parent, PlayEventName, false);

			USubsonicEventCollection* Child = MakeCollection();
			Child->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));
			Subsystem->OverrideInheritedEvent(Child, PlayEventName);

			const FString Error = CaptureError(*TestRunner, TEXT("so an override of it can't be public"), [this, Child]()
			{
				Subsystem->SetEventPublic(Child, PlayEventName, true);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("can't be public"))));

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Child);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->bIsPublic));
		}

		TEST_METHOD(SetActionKeepsTheTagsOfAHandleItNamesAgain)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, FootstepsName.ToString());
			const FName LoudTag = "Loud";
			ASSERT_THAT(IsTrue(AudioHandleTypes::SetHandleTags(*Collection, FootstepsName, { LoudTag })));

			const FInstancedStruct Copy = Subsystem->GetAction(Collection, PlayEventName, 0);
			Subsystem->SetAction(Collection, PlayEventName, 0, Copy);

			const FSubsonicParameterStore& Parameters = Collection->GetDefinition().GetParameters();
			const FPropertyBagPropertyDesc* Desc = Parameters.FindPropertyDescByName(FootstepsName);
			ASSERT_THAT(IsNotNull(Desc));
			const Core::FDataStoreHandle* Handle = Core::DataStoreNames::FindAudioHandle(Parameters, *Desc);
			ASSERT_THAT(IsNotNull(Handle));
			ASSERT_THAT(IsTrue(Handle->Tags == TArray<FName>{ LoudTag }));

			// A path spelling an index another way can't reach a bound value under it.
			const FString Error = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.SoundData[ 0 ].EntryData' must index arrays with plain numbers"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[ 0 ].EntryData", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("plain numbers"))));

			const FString SuffixError = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.SoundData[0]x.EntryData' must index arrays with plain numbers"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[0]x.EntryData", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(SuffixError.Contains(TEXT("plain numbers"))));

			const FString RepeatedError = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.SoundData[0][1].EntryData' must index arrays with plain numbers"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[0][1].EntryData", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(RepeatedError.Contains(TEXT("plain numbers"))));

			const FString NestedError = CaptureError(*TestRunner, TEXT("'Context.Sound.Container.SoundData[[0].EntryData' must index arrays with plain numbers"), [this, Collection]()
			{
				Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.SoundData[[0].EntryData", TEXT("()"));
			});
			ASSERT_THAT(IsTrue(NestedError.Contains(TEXT("plain numbers"))));
		}

		TEST_METHOD(SelectionFollowsTheEditThatMovedIt)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddEvent(Collection, HitEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());

			const auto ResolveAfter = [Collection](const Core::FActionHandle& Selection, TFunctionRef<void()> Edit)
			{
				const FEventCollectionSelectionSnapshot Snapshot = SnapshotSelection(Collection->GetDefinition(), Selection);
				Edit();
				return ResolveSelection(Collection->GetDefinition(), Snapshot);
			};

			// An insert before the selected action shifts it.
			Core::FActionHandle Selection = ResolveAfter(MakeSelection(*Collection, PlayEventName, 1), [this, Collection]()
			{
				Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), 0);
			});
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, PlayEventName, 2)));

			// A move takes it to another event.
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->MoveAction(Collection, PlayEventName, 2, HitEventName, 0); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, HitEventName, 0)));

			// A property edit keeps it in place.
			Selection = MakeSelection(*Collection, PlayEventName, 1);
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->SetActionProperty(Collection, PlayEventName, 1, "MaxCount", TEXT("2")); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, PlayEventName, 1)));

			// Removing it selects the next action, and the last one when it was last.
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->RemoveAction(Collection, PlayEventName, 1); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, PlayEventName, 1)));
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->RemoveAction(Collection, PlayEventName, 1); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, PlayEventName, 0)));

			// Removing the event's last action selects the event.
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->RemoveAction(Collection, PlayEventName, 0); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, PlayEventName, INDEX_NONE)));

			// An event row follows a rename, and clears when the event goes.
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->RenameEvent(Collection, PlayEventName, ImpactEventName); });
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Collection, ImpactEventName, INDEX_NONE)));
			Selection = ResolveAfter(Selection, [this, Collection]() { Subsystem->RemoveEvent(Collection, ImpactEventName); });
			ASSERT_THAT(IsTrue(Selection.Event.EventName.IsNone()));
		}

		TEST_METHOD(SelectionFollowsParentEditsAndOverrideRenames)
		{
			using namespace EventCollectionEditorSubsystemTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, PlayEventName);
			Subsystem->AddAction(Parent, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Parent, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			USubsonicEventCollection* Child = MakeCollection();
			Child->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));

			// A child's inherited action follows an insert made in the parent.
			const Core::FActionHandle InheritedAction = MakeSelection(*Child, PlayEventName, 1);
			const FEventCollectionSelectionSnapshot ChildSnapshot = SnapshotSelection(Child->GetDefinition(), InheritedAction);
			Subsystem->AddAction(Parent, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct(), 0);
			Core::FActionHandle Selection = ResolveSelection(Child->GetDefinition(), ChildSnapshot);
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Child, PlayEventName, 2)));

			// Renaming an override follows it, though the inherited event keeps the old name.
			Subsystem->OverrideInheritedEvent(Child, PlayEventName);
			const Core::FActionHandle OverrideRow = MakeSelection(*Child, PlayEventName, INDEX_NONE);
			const FEventCollectionSelectionSnapshot OverrideSnapshot = SnapshotSelection(Child->GetDefinition(), OverrideRow);
			Subsystem->RenameEvent(Child, PlayEventName, ImpactEventName);
			Selection = ResolveSelection(Child->GetDefinition(), OverrideSnapshot);
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Child, ImpactEventName, INDEX_NONE)));

			// An action follows its event's rename, which copies the event's actions.
			const Core::FActionHandle RenamedAction = MakeSelection(*Child, ImpactEventName, 1);
			const FEventCollectionSelectionSnapshot RenameSnapshot = SnapshotSelection(Child->GetDefinition(), RenamedAction);
			Subsystem->RenameEvent(Child, ImpactEventName, HitEventName);
			Selection = ResolveSelection(Child->GetDefinition(), RenameSnapshot);
			ASSERT_THAT(IsTrue(Selection == MakeSelection(*Child, HitEventName, 1)));

			// A selection naming an event that was already gone doesn't take a new event's name.
			const Core::FActionHandle StaleRow = MakeSelection(*Child, ImpactEventName, INDEX_NONE);
			const FEventCollectionSelectionSnapshot StaleSnapshot = SnapshotSelection(Child->GetDefinition(), StaleRow);
			Subsystem->AddEvent(Child, FootstepsName);
			ASSERT_THAT(IsTrue(Child->GetDefinition().ContainsEvent(FootstepsName)));
			Selection = ResolveSelection(Child->GetDefinition(), StaleSnapshot);
			ASSERT_THAT(IsTrue(Selection.Event.EventName.IsNone()));
		}
	};
} // namespace UE::Subsonic::Editor::Test
