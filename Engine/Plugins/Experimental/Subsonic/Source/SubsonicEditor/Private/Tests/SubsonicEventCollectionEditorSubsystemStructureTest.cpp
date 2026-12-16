// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetToolsModule.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "CQTest.h"
#include "Editor.h"
#include "IAssetTools.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "ObjectTools.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicCollectionUtilities.h"
#include "SubsonicEditorSubsystem.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicPropertyBindingExtension.h"
#include "SubsonicValidation.h"
#include "Tests/SubsonicEditorTestTransactions.h"
#include "UObject/Package.h"


namespace UE::Subsonic::Editor::Test
{
	namespace EventCollectionEditorSubsystemStructureTestPrivate
	{
		const FName PlayEventName = "Play";
		const FName HitEventName = "Hit";
		const FName GainName = "Gain";
		const FName FootstepsName = "Footsteps";
		const FName VolumePath = "Context.Sound.Container.SoundData[0].EntryData.Volume";
		const FName PermissionOwner = "SubsonicEventCollectionEditorSubsystemStructureTest";
		const TCHAR* TestFolder = TEXT("/Game/SubsonicEventCollectionEditorSubsystemStructureTest");
		const TCHAR* HiddenFolder = TEXT("/Game/SubsonicEventCollectionEditorSubsystemStructureTest/Hidden");

		// Transactional; Modify records nothing without it.
		USubsonicEventCollection* MakeCollection()
		{
			return NewObject<USubsonicEventCollection>(GetTransientPackage(), NAME_None, RF_Transactional);
		}

		// Deletes the collections a test made, skipping any a failed setup didn't make.
		void DeleteCollections(TArray<UObject*> Collections)
		{
			Collections.Remove(nullptr);
			if (!Collections.IsEmpty())
			{
				ObjectTools::DeleteObjectsUnchecked(Collections);
			}
		}

		FString MakeAssetName()
		{
			return FString::Printf(TEXT("SSC_Test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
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

		void AddFloatParameter(USubsonicEventCollection& Collection, FName Name)
		{
			Collection.GetMutableDefinition().GetMutableParameters().GetParameters().AddProperty(Name, EPropertyBagPropertyType::Float);
		}

		Core::FSubsonicEventActionBase* FindMutableAction(USubsonicEventCollection& Collection, FName EventName, int32 ActionIndex)
		{
			const Core::FActionHandle ActionHandle { .Event = { .Collection = Collection.GetHandle(), .EventName = EventName }, .Index = ActionIndex };
			Core::FSubsonicEventActionDefinition* ActionDefinition = Collection.GetMutableDefinition().FindMutableAction(ActionHandle);
			return ActionDefinition ? ActionDefinition->GetMutableActionBase() : nullptr;
		}

		// A collection with a Gain parameter and a Play event whose Play Source plays on Footsteps at a volume Gain drives.
		USubsonicEventCollection* MakeCollectionWithBoundPlay(USubsonicEventCollectionEditorSubsystem& Subsystem)
		{
			USubsonicEventCollection* Collection = MakeCollection();
			AddFloatParameter(*Collection, GainName);
			Subsystem.AddEvent(Collection, PlayEventName);
			Subsystem.AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem.SetActionAudioHandle(Collection, PlayEventName, 0, FootstepsName.ToString());
			Core::FSubsonicEventActionBase* Action = FindMutableAction(*Collection, PlayEventName, 0);
			if (Action)
			{
				Action->AddPropertyBinding(GainName, VolumePath);
			}
			return Collection;
		}

		TArray<FSubsonicValidationFinding> FindFindings(const TArray<FSubsonicValidationFinding>& Findings, FName ProducerId)
		{
			return Findings.FilterByPredicate([ProducerId](const FSubsonicValidationFinding& Finding) { return Finding.ProducerId == ProducerId; });
		}

		// Saves Collection through an archive that writes object references as paths, renames ActionType in the saved data,
		// and loads it into a new collection, as loading an asset whose action type no longer exists does.
		USubsonicEventCollection* LoadWithMissingActionType(USubsonicEventCollection& Collection, const UScriptStruct& ActionType, int32& OutNumRenamed)
		{
			TArray<uint8> Bytes;
			{
				FMemoryWriter Writer(Bytes);
				FObjectAndNameAsStringProxyArchive SaveArchive(Writer, false /* bInLoadIfFindFails */);
				Collection.Serialize(SaveArchive);
			}

			// The path is written as ANSI text; a missing type of the same length keeps the data well formed.
			const FString TypePath = ActionType.GetPathName();
			const FString MissingPath = TypePath.LeftChop(4) + TEXT("Gone");
			const FTCHARToUTF8 TypeText(*TypePath);
			const FTCHARToUTF8 MissingText(*MissingPath);
			const int32 TextLength = TypeText.Length();
			OutNumRenamed = 0;
			for (int32 Offset = 0; Offset + TextLength <= Bytes.Num(); ++Offset)
			{
				if (FMemory::Memcmp(Bytes.GetData() + Offset, TypeText.Get(), TextLength) == 0)
				{
					FMemory::Memcpy(Bytes.GetData() + Offset, MissingText.Get(), TextLength);
					++OutNumRenamed;
				}
			}

			USubsonicEventCollection* Loaded = MakeCollection();
			FMemoryReader Reader(Bytes);
			FObjectAndNameAsStringProxyArchive LoadArchive(Reader, false /* bInLoadIfFindFails */);
			Loaded->Serialize(LoadArchive);
			return Loaded;
		}
	} // namespace EventCollectionEditorSubsystemStructureTestPrivate

	TEST_CLASS_WITH_FLAGS(EventCollectionEditorSubsystemStructureTest, "Audio.Subsonic.Editor",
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

		TEST_METHOD(AddParentInheritsItsEventsInOneUndoStep)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, PlayEventName);
			USubsonicEventCollection* Child = MakeCollection();
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			Subsystem->AddParent(Child, Parent);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));
			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(AreEqual(1, Description.Parents.Num()));
			ASSERT_THAT(IsTrue(Description.Parents[0] == Parent));
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->bIsInherited));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(IsTrue(Description.Parents.IsEmpty()));
			ASSERT_THAT(IsNull(FindEvent(Description, PlayEventName)));

			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(AreEqual(1, Description.Parents.Num()));
			ASSERT_THAT(IsNotNull(FindEvent(Description, PlayEventName)));
		}

		TEST_METHOD(AddParentRefusesACycleAndLeavesTheCollectionUnchanged)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Grandparent = MakeCollection();
			USubsonicEventCollection* Parent = MakeCollection();
			USubsonicEventCollection* Child = MakeCollection();
			Subsystem->AddParent(Parent, Grandparent);
			Subsystem->AddParent(Child, Parent);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			FString Error = CaptureError(*TestRunner, TEXT("would form a cycle"), [this, Grandparent, Child]() { Subsystem->AddParent(Grandparent, Child); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("GetChildren lists what inherits"))));
			ASSERT_THAT(IsTrue(Subsystem->DescribeEventCollection(Grandparent).Parents.IsEmpty()));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));

			Error = CaptureError(*TestRunner, TEXT("can't inherit from itself"), [this, Child]() { Subsystem->AddParent(Child, Child); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("pass another collection as Parent"))));

			Error = CaptureError(*TestRunner, TEXT("(see Parents in DescribeEventCollection)"), [this, Child, Parent]() { Subsystem->AddParent(Child, Parent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("already inherits from"))));

			Error = CaptureError(*TestRunner, TEXT("Parent must not be null"), [this, Child]() { Subsystem->AddParent(Child, nullptr); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("Parent must not be null"))));

			Error = CaptureError(*TestRunner, TEXT("Collection must not be null"), [this, Parent]() { Subsystem->AddParent(nullptr, Parent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("Collection must not be null"))));
			ASSERT_THAT(AreEqual(1, Subsystem->DescribeEventCollection(Child).Parents.Num()));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));
		}

		TEST_METHOD(AddParentRefusesAHiddenOrTransientParentOfASavedCollection)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Collection = Subsystem->CreateEventCollection(TestFolder, MakeAssetName());
			USubsonicEventCollection* HiddenParent = Subsystem->CreateEventCollection(HiddenFolder, MakeAssetName());
			IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
			ON_SCOPE_EXIT
			{
				AssetTools.GetFolderPermissionList()->UnregisterOwner(PermissionOwner);
				AssetTools.GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
				DeleteCollections({ Collection, HiddenParent });
			};
			ASSERT_THAT(IsNotNull(Collection));
			ASSERT_THAT(IsNotNull(HiddenParent));
			Subsystem->AddEvent(Collection, PlayEventName);
			AssetTools.GetFolderPermissionList()->AddDenyListItem(PermissionOwner, HiddenFolder);

			// Each call raises the same error, naming itself.
			TestRunner->AddExpectedMessagePlain(TEXT("is not accessible"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 8);
			FString Error = CaptureRaisedError([this, Collection, HiddenParent]() { Subsystem->AddParent(Collection, HiddenParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("AddParent"))));
			Error = CaptureRaisedError([this, Collection, HiddenParent]() { Subsystem->RemoveParent(Collection, HiddenParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("RemoveParent"))));
			Error = CaptureRaisedError([this, HiddenParent]() { Subsystem->GetChildren(HiddenParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("GetChildren"))));
			Error = CaptureRaisedError([this, Collection, HiddenParent]() { Subsystem->CopyEvent(HiddenParent, PlayEventName, Collection); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyEvent"))));
			Error = CaptureRaisedError([this, Collection, HiddenParent]() { Subsystem->CopyActions(HiddenParent, PlayEventName, { 0 }, Collection, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyActions"))));
			Error = CaptureRaisedError([this, HiddenParent]() { Subsystem->ClearActions(HiddenParent, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("ClearActions"))));
			Error = CaptureRaisedError([this, HiddenParent]() { Subsystem->ValidateEventCollection(HiddenParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("ValidateEventCollection"))));
			USubsonicEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>();
			ASSERT_THAT(IsNotNull(EditorSubsystem));
			Error = CaptureRaisedError([EditorSubsystem, HiddenParent]() { EditorSubsystem->GetFavoriteEvents(HiddenParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("GetFavoriteEvents"))));

			USubsonicEventCollection* TransientParent = MakeCollection();
			Error = CaptureError(*TestRunner, TEXT("isn't a saved asset"), [this, Collection, TransientParent]() { Subsystem->AddParent(Collection, TransientParent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("create the parent with CreateEventCollection"))));
			ASSERT_THAT(IsTrue(Subsystem->DescribeEventCollection(Collection).Parents.IsEmpty()));

			// A copy into a collection the user can't write is refused, as other edits are.
			Subsystem->AddEvent(TransientParent, PlayEventName);
			Subsystem->AddAction(TransientParent, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			AssetTools.GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, TestFolder);
			Error = CaptureError(*TestRunner, TEXT("is read-only"), [this, Collection, TransientParent]() { Subsystem->CopyActions(TransientParent, PlayEventName, { 0 }, Collection, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyActions"))));
			const FSubsonicEventCollectionDescription Unchanged = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* UnchangedPlay = FindEvent(Unchanged, PlayEventName);
			ASSERT_THAT(IsNotNull(UnchangedPlay));
			ASSERT_THAT(IsTrue(UnchangedPlay->Actions.IsEmpty()));
		}

		TEST_METHOD(ValidationSaysWhenABindingsPathNoLongerExists)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Collection = MakeCollectionWithBoundPlay(*Subsystem);
			Core::FSubsonicEventActionBase* Action = FindMutableAction(*Collection, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(Action));
			const FName MissingPath = "Context.NoSuchMember";
			Action->AddPropertyBinding(GainName, MissingPath);

			const TArray<FSubsonicValidationFinding> StaleFindings = FindFindings(Subsystem->ValidateEventCollection(Collection), Core::Validation::StaleBindingProducerId);
			ASSERT_THAT(AreEqual(1, StaleFindings.Num()));
			ASSERT_THAT(AreEqual(PlayEventName, StaleFindings[0].EventName));
			ASSERT_THAT(AreEqual(0, StaleFindings[0].ActionIndex));
			ASSERT_THAT(AreEqual(GainName, StaleFindings[0].ParameterName));
			const FString ExpectedMessage = FString::Printf(TEXT("'%s' no longer exists on this action, so its binding to parameter '%s' does nothing. The binding is removed on the next edit or reload."),
				*MissingPath.ToString(), *GainName.ToString());
			ASSERT_THAT(AreEqual(ExpectedMessage, StaleFindings[0].Message.ToString()));
		}

		TEST_METHOD(RemoveParentLeavesAnOverrideLocalAndKeepsItsDanglingBinding)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = MakeCollectionWithBoundPlay(*Subsystem);
			USubsonicEventCollection* Child = MakeCollection();
			Subsystem->AddParent(Child, Parent);
			Subsystem->OverrideInheritedEvent(Child, PlayEventName);

			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Child);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->bIsOverridden));
			ASSERT_THAT(IsTrue(FindFindings(Subsystem->ValidateEventCollection(Child), Core::Validation::StaleBindingProducerId).IsEmpty()));

			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->RemoveParent(Child, Parent);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));

			Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(IsTrue(Description.Parents.IsEmpty()));
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->bIsOverridden));
			ASSERT_THAT(IsFalse(Play->bIsInherited));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));
			const FName* BoundParameter = Play->Actions[0].Bindings.Find(VolumePath);
			ASSERT_THAT(IsNotNull(BoundParameter));
			ASSERT_THAT(AreEqual(GainName, *BoundParameter));

			const TArray<FSubsonicValidationFinding> StaleFindings = FindFindings(Subsystem->ValidateEventCollection(Child), Core::Validation::StaleBindingProducerId);
			ASSERT_THAT(AreEqual(1, StaleFindings.Num()));
			ASSERT_THAT(AreEqual(PlayEventName, StaleFindings[0].EventName));
			ASSERT_THAT(AreEqual(0, StaleFindings[0].ActionIndex));
			ASSERT_THAT(AreEqual(GainName, StaleFindings[0].ParameterName));
			ASSERT_THAT(IsTrue(StaleFindings[0].Severity == ESubsonicValidationSeverity::Warning));
			const FString ExpectedMessage = FString::Printf(TEXT("'%s' is bound to parameter '%s', but no parameter of this event, this collection or its parents can drive it. The binding is removed on the next edit or reload."),
				*VolumePath.ToString(), *GainName.ToString());
			ASSERT_THAT(AreEqual(ExpectedMessage, StaleFindings[0].Message.ToString()));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(AreEqual(1, Description.Parents.Num()));
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->bIsOverridden));

			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			Description = Subsystem->DescribeEventCollection(Child);
			ASSERT_THAT(IsTrue(Description.Parents.IsEmpty()));
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->bIsOverridden));
		}

		TEST_METHOD(RemoveParentRefusesACollectionThatIsNotAParent)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			USubsonicEventCollection* Child = MakeCollection();
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			FString Error = CaptureError(*TestRunner, TEXT("doesn't inherit from"), [this, Child, Parent]() { Subsystem->RemoveParent(Child, Parent); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("see Parents in DescribeEventCollection"))));

			Error = CaptureError(*TestRunner, TEXT("Parent must not be null"), [this, Child]() { Subsystem->RemoveParent(Child, nullptr); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("RemoveParent"))));

			Error = CaptureError(*TestRunner, TEXT("RemoveParent: Collection must not be null"), [this, Parent]() { Subsystem->RemoveParent(nullptr, Parent); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));
		}

		TEST_METHOD(GetChildrenFindsARegisteredChild)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = Subsystem->CreateEventCollection(TestFolder, MakeAssetName());
			USubsonicEventCollection* Child = Subsystem->CreateEventCollection(TestFolder, MakeAssetName());
			ON_SCOPE_EXIT
			{
				DeleteCollections({ Child, Parent });
			};
			ASSERT_THAT(IsNotNull(Parent));
			ASSERT_THAT(IsNotNull(Child));

			ASSERT_THAT(IsTrue(Subsystem->GetChildren(Parent).IsEmpty()));
			Subsystem->AddParent(Child, Parent);

			const TArray<FSoftObjectPath> Children = Subsystem->GetChildren(Parent);
			ASSERT_THAT(AreEqual(1, Children.Num()));
			ASSERT_THAT(IsTrue(Children[0] == FSoftObjectPath(Child)));
			ASSERT_THAT(IsTrue(Subsystem->GetChildren(Child).IsEmpty()));

			const FString Error = CaptureError(*TestRunner, TEXT("GetChildren: Collection must not be null"), [this]() { Subsystem->GetChildren(nullptr); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));
		}

		TEST_METHOD(CopyEventAcrossCollectionsMatchesAddExistingEvent)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Source = MakeCollectionWithBoundPlay(*Subsystem);

			// Each target holds Footsteps as a parameter, so the copied audio object must take another name.
			USubsonicEventCollection* ScriptTarget = MakeCollection();
			USubsonicEventCollection* EditorTarget = MakeCollection();
			AddFloatParameter(*ScriptTarget, FootstepsName);
			AddFloatParameter(*EditorTarget, FootstepsName);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			const FName ScriptName = Subsystem->CopyEvent(Source, PlayEventName, ScriptTarget);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));

			// The steps of the editor's Add Existing Event (FEventCollectionEditor::HandlePickEvent).
			const Core::FSubsonicEvent* SourceEvent = Source->GetDefinition().FindEffectiveEvent(PlayEventName);
			ASSERT_THAT(IsNotNull(SourceEvent));
			Core::FSubsonicEvent Instance = Core::CollectionUtilities::DuplicateEventForReuse(*SourceEvent);
			const TArray<FName> BoundNames = EventCollectionEdits::GetBoundNames(Instance);
			const FName EditorName = EventCollectionEdits::MakeUniqueEventName(EditorTarget->GetDefinition(), PlayEventName, BoundNames);
			TransactEventCollection(INVTEXT("Add event copied from collection"), *EditorTarget, [EditorTarget, EditorName, &Instance](Core::FSubsonicEventCollectionDefinition& Definition)
			{
				EventCollectionEdits::AddEventFromCollection(*EditorTarget, Definition, EditorName, MoveTemp(Instance));
			});

			ASSERT_THAT(AreEqual(EditorName, ScriptName));
			ASSERT_THAT(AreEqual(PlayEventName, ScriptName));
			const FSubsonicEventCollectionDescription ScriptDescription = Subsystem->DescribeEventCollection(ScriptTarget);
			const FSubsonicEventCollectionDescription EditorDescription = Subsystem->DescribeEventCollection(EditorTarget);
			const FSubsonicEventDescription* ScriptEvent = FindEvent(ScriptDescription, ScriptName);
			const FSubsonicEventDescription* EditorEvent = FindEvent(EditorDescription, EditorName);
			ASSERT_THAT(IsNotNull(ScriptEvent));
			ASSERT_THAT(IsNotNull(EditorEvent));
			ASSERT_THAT(AreEqual(1, ScriptEvent->Actions.Num()));
			ASSERT_THAT(AreEqual(EditorEvent->Actions.Num(), ScriptEvent->Actions.Num()));

			const FSubsonicActionDescription& ScriptAction = ScriptEvent->Actions[0];
			const FSubsonicActionDescription& EditorAction = EditorEvent->Actions[0];
			ASSERT_THAT(IsTrue(ScriptAction.Type == EditorAction.Type));
			ASSERT_THAT(IsTrue(ScriptAction.Properties.OrderIndependentCompareEqual(EditorAction.Properties)));
			ASSERT_THAT(IsTrue(ScriptAction.Bindings.OrderIndependentCompareEqual(EditorAction.Bindings)));

			// The collection parameter's binding is cleared, and the audio object is renamed away from the parameter.
			ASSERT_THAT(IsNull(ScriptAction.Bindings.Find(VolumePath)));
			ASSERT_THAT(AreEqual(1, ScriptAction.AudioHandles.Num()));
			ASSERT_THAT(AreEqual(1, EditorAction.AudioHandles.Num()));
			ASSERT_THAT(AreEqual(EditorAction.AudioHandles[0].HandleName, ScriptAction.AudioHandles[0].HandleName));
			ASSERT_THAT(IsFalse(ScriptAction.AudioHandles[0].HandleName == FootstepsName));

			const FSubsonicEventCollectionDescription SourceDescription = Subsystem->DescribeEventCollection(Source);
			const FSubsonicEventDescription* SourcePlay = FindEvent(SourceDescription, PlayEventName);
			ASSERT_THAT(IsNotNull(SourcePlay));
			ASSERT_THAT(IsFalse(SourcePlay->Actions.IsEmpty()));
			ASSERT_THAT(IsNotNull(SourcePlay->Actions[0].Bindings.Find(VolumePath)));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsNull(FindEvent(Subsystem->DescribeEventCollection(ScriptTarget), ScriptName)));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsNotNull(FindEvent(Subsystem->DescribeEventCollection(ScriptTarget), ScriptName)));
		}

		TEST_METHOD(CopyEventWithinACollectionPicksTheNextFreeSuffix)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Collection = MakeCollectionWithBoundPlay(*Subsystem);
			ASSERT_THAT(AreEqual(FName("Play_1"), Subsystem->CopyEvent(Collection, PlayEventName, Collection)));
			ASSERT_THAT(AreEqual(FName("Play_2"), Subsystem->CopyEvent(Collection, PlayEventName, Collection)));
			ASSERT_THAT(AreEqual(HitEventName, Subsystem->CopyEvent(Collection, PlayEventName, Collection, HitEventName)));

			// A duplicate keeps every binding, as the collection's parameters still drive them.
			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Copy = FindEvent(Description, "Play_1");
			ASSERT_THAT(IsNotNull(Copy));
			ASSERT_THAT(IsFalse(Copy->Actions.IsEmpty()));
			ASSERT_THAT(IsFalse(Copy->Actions[0].AudioHandles.IsEmpty()));
			ASSERT_THAT(IsNotNull(Copy->Actions[0].Bindings.Find(VolumePath)));
			ASSERT_THAT(AreEqual(FootstepsName, Copy->Actions[0].AudioHandles[0].HandleName));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsNull(FindEvent(Subsystem->DescribeEventCollection(Collection), HitEventName)));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsNotNull(FindEvent(Subsystem->DescribeEventCollection(Collection), HitEventName)));
		}

		TEST_METHOD(CopyEventPicksANameNoAudioObjectOfTheTargetHolds)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Source = MakeCollectionWithBoundPlay(*Subsystem);
			USubsonicEventCollection* Target = MakeCollection();
			Subsystem->AddEvent(Target, HitEventName);
			Subsystem->AddAction(Target, HitEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->SetActionAudioHandle(Target, HitEventName, 0, PlayEventName.ToString());

			const FName CopyName = Subsystem->CopyEvent(Source, PlayEventName, Target);
			ASSERT_THAT(AreEqual(FName("Play_1"), CopyName));
			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Target);
			const FSubsonicEventDescription* Hit = FindEvent(Description, HitEventName);
			ASSERT_THAT(IsNotNull(Hit));
			ASSERT_THAT(IsFalse(Hit->Actions.IsEmpty()));
			ASSERT_THAT(IsFalse(Hit->Actions[0].AudioHandles.IsEmpty()));
			ASSERT_THAT(AreEqual(PlayEventName, Hit->Actions[0].AudioHandles[0].HandleName));
		}

		TEST_METHOD(CopyEventRefusesTakenNamesAndMissingEvents)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, HitEventName);
			USubsonicEventCollection* Collection = MakeCollectionWithBoundPlay(*Subsystem);
			Subsystem->AddParent(Collection, Parent);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			FString Error = CaptureError(*TestRunner, TEXT("already has an event 'Play'"), [this, Collection]() { Subsystem->CopyEvent(Collection, PlayEventName, Collection, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("or None to pick a free one"))));

			Error = CaptureError(*TestRunner, TEXT("already inherits an event 'Hit'"), [this, Collection]() { Subsystem->CopyEvent(Collection, PlayEventName, Collection, HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("pass another NewName"))));

			Error = CaptureError(*TestRunner, TEXT("CopyEvent: 'Gain' is already"), [this, Collection]() { Subsystem->CopyEvent(Collection, PlayEventName, Collection, GainName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("need different names"))));

			Error = CaptureError(*TestRunner, TEXT("has no event 'Missing'"), [this, Collection]() { Subsystem->CopyEvent(Collection, "Missing", Collection); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("see DescribeEventCollection"))));

			USubsonicEventCollection* OtherTarget = MakeCollection();
			Error = CaptureError(*TestRunner, TEXT("names an audio object the copied actions use"), [this, Collection, OtherTarget]() { Subsystem->CopyEvent(Collection, PlayEventName, OtherTarget, FootstepsName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("pass another NewName"))));

			Error = CaptureError(*TestRunner, TEXT("Source must not be null"), [this, Collection]() { Subsystem->CopyEvent(nullptr, PlayEventName, Collection); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyEvent"))));

			Error = CaptureError(*TestRunner, TEXT("Target must not be null"), [this, Collection]() { Subsystem->CopyEvent(Collection, PlayEventName, nullptr); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyEvent"))));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));

			// An inherited event can be copied.
			ASSERT_THAT(AreEqual(FName("Hit_1"), Subsystem->CopyEvent(Collection, HitEventName, Collection)));
		}

		TEST_METHOD(ClearActionsRemovesEveryActionInOneUndoStep)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddEvent(Collection, HitEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			Subsystem->ClearActions(Collection, PlayEventName);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));
			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->Actions.IsEmpty()));

			// Clearing an event with no actions changes nothing.
			Subsystem->ClearActions(Collection, HitEventName);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(3, Play->Actions.Num()));
			ASSERT_THAT(IsTrue(Play->Actions[1].Type == FSubsonicEventAction_GeneratorSourceStop::StaticStruct()));

			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->Actions.IsEmpty()));

			USubsonicEventCollection* Child = MakeCollection();
			Subsystem->AddParent(Child, Collection);
			FString Error = CaptureError(*TestRunner, TEXT("call OverrideInheritedEvent to edit it"), [this, Child]() { Subsystem->ClearActions(Child, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("ClearActions"))));

			Error = CaptureError(*TestRunner, TEXT("has no event 'Missing'"), [this, Collection]() { Subsystem->ClearActions(Collection, "Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("ClearActions"))));

			Error = CaptureError(*TestRunner, TEXT("ClearActions: Collection must not be null"), [this]() { Subsystem->ClearActions(nullptr, PlayEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));
		}

		TEST_METHOD(ValidateEventCollectionLocatesFindingsAndRaisesOnlyOnErrors)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			// A Play Source with no audio object is an error on its row.
			USubsonicEventCollection* Collection = MakeCollection();
			Subsystem->AddEvent(Collection, PlayEventName);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, FootstepsName.ToString());

			const TArray<FSubsonicValidationFinding> Findings = Subsystem->ValidateEventCollection(Collection);
			const TArray<FSubsonicValidationFinding> HandleFindings = FindFindings(Findings, Core::Validation::AudioHandleProducerId);
			ASSERT_THAT(AreEqual(1, HandleFindings.Num()));
			ASSERT_THAT(IsTrue(HandleFindings[0].Severity == ESubsonicValidationSeverity::Error));
			ASSERT_THAT(AreEqual(PlayEventName, HandleFindings[0].EventName));
			ASSERT_THAT(AreEqual(1, HandleFindings[0].ActionIndex));
			ASSERT_THAT(IsFalse(HandleFindings[0].Message.IsEmpty()));

			const FString Error = CaptureError(*TestRunner, TEXT("validation error(s)"), [this, Collection]() { Subsystem->ValidateEventCollection(Collection, true); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("event 'Play' action 1: ") + HandleFindings[0].Message.ToString())));

			// A warning alone doesn't raise.
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 1, FootstepsName.ToString());
			Core::FSubsonicEventActionBase* Action = FindMutableAction(*Collection, PlayEventName, 1);
			ASSERT_THAT(IsNotNull(Action));
			Action->AddPropertyBinding(GainName, VolumePath);
			TArray<FSubsonicValidationFinding> WarningFindings;
			const FString WarningError = CaptureRaisedError([this, Collection, &WarningFindings]() { WarningFindings = Subsystem->ValidateEventCollection(Collection, true); });
			ASSERT_THAT(IsTrue(WarningError.IsEmpty()));
			ASSERT_THAT(AreEqual(1, FindFindings(WarningFindings, Core::Validation::StaleBindingProducerId).Num()));
			ASSERT_THAT(IsFalse(WarningFindings.ContainsByPredicate([](const FSubsonicValidationFinding& Finding) { return Finding.Severity == ESubsonicValidationSeverity::Error; })));

			const FString NullError = CaptureError(*TestRunner, TEXT("ValidateEventCollection: Collection must not be null"), [this]() { Subsystem->ValidateEventCollection(nullptr); });
			ASSERT_THAT(IsFalse(NullError.IsEmpty()));
		}

		TEST_METHOD(FailedToLoadActionIsDescribedAndRefusesEdits)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Saved = MakeCollection();
			Subsystem->AddEvent(Saved, PlayEventName);
			Subsystem->AddAction(Saved, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Saved, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			TestRunner->AddExpectedMessagePlain(TEXT("Unable to find serialized UScriptStruct"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
			int32 NumRenamed = 0;
			USubsonicEventCollection* Collection = LoadWithMissingActionType(*Saved, *FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), NumRenamed);
			ASSERT_THAT(AreEqual(1, NumRenamed));

			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(2, Play->Actions.Num()));
			ASSERT_THAT(IsFalse(Play->Actions[0].bFailedToLoad));
			ASSERT_THAT(IsTrue(Play->Actions[1].bFailedToLoad));
			ASSERT_THAT(IsNull(Play->Actions[1].Type.Get()));

			// Each edit to the action raises the same error.
			TestRunner->AddExpectedMessagePlain(TEXT("action 1 of event 'Play' failed to load"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
			FString Error = CaptureRaisedError([this, Collection]() { Subsystem->SetActionProperty(Collection, PlayEventName, 1, "Access", TEXT("Public")); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("replace it with SetAction or remove it with RemoveAction"))));
			Error = CaptureRaisedError([this, Collection]() { Subsystem->SetActionAudioHandle(Collection, PlayEventName, 1, FootstepsName.ToString()); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("SetActionAudioHandle"))));
			Error = CaptureRaisedError([this, Collection]() { Subsystem->SetContainerSound(Collection, PlayEventName, 1, nullptr); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("SetContainerSound"))));

			// Disabling, moving and replacing it still work.
			Subsystem->SetActionEnabled(Collection, PlayEventName, 1, false);
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->Actions[1].bIsEnabled));

			Subsystem->MoveAction(Collection, PlayEventName, 1, PlayEventName, 0);
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->Actions[0].bFailedToLoad));

			FInstancedStruct StopAction;
			StopAction.InitializeAs(FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Subsystem->SetAction(Collection, PlayEventName, 0, StopAction);
			Description = Subsystem->DescribeEventCollection(Collection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsFalse(Play->Actions[0].bFailedToLoad));
			ASSERT_THAT(IsTrue(Play->Actions[0].Type == FSubsonicEventAction_GeneratorSourceStop::StaticStruct()));

			// So do removing and clearing, on fresh loads.
			USubsonicEventCollection* RemovedCollection = LoadWithMissingActionType(*Saved, *FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), NumRenamed);
			Subsystem->RemoveAction(RemovedCollection, PlayEventName, 1);
			Description = Subsystem->DescribeEventCollection(RemovedCollection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(1, Play->Actions.Num()));

			USubsonicEventCollection* ClearedCollection = LoadWithMissingActionType(*Saved, *FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), NumRenamed);
			Subsystem->ClearActions(ClearedCollection, PlayEventName);
			Description = Subsystem->DescribeEventCollection(ClearedCollection);
			Play = FindEvent(Description, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(IsTrue(Play->Actions.IsEmpty()));
		}

		TEST_METHOD(FavoriteEventsRoundTrip)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>();
			ASSERT_THAT(IsNotNull(EditorSubsystem));

			USubsonicEventCollection* Parent = Subsystem->CreateEventCollection(TestFolder, MakeAssetName());
			ASSERT_THAT(IsNotNull(Parent));
			ON_SCOPE_EXIT
			{
				EditorSubsystem->RemoveFavoritesForCollection(FSoftObjectPath(Parent));
				ObjectTools::DeleteObjectsUnchecked({ Parent });
			};
			Subsystem->AddEvent(Parent, PlayEventName);
			Subsystem->AddEvent(Parent, HitEventName);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetFavoriteEvents(Parent).IsEmpty()));

			EditorSubsystem->AddFavoriteEvent(Parent, PlayEventName);
			TArray<FName> Favorites = EditorSubsystem->GetFavoriteEvents(Parent);
			ASSERT_THAT(AreEqual(1, Favorites.Num()));
			ASSERT_THAT(AreEqual(PlayEventName, Favorites[0]));

			// An inherited event is starred in the collection that defines it.
			USubsonicEventCollection* Child = MakeCollection();
			Subsystem->AddParent(Child, Parent);
			ASSERT_THAT(AreEqual(1, EditorSubsystem->GetFavoriteEvents(Child).Num()));
			EditorSubsystem->AddFavoriteEvent(Child, HitEventName);
			ASSERT_THAT(IsTrue(EditorSubsystem->IsEventFavorited(FSoftObjectPath(Parent), HitEventName)));
			ASSERT_THAT(AreEqual(2, EditorSubsystem->GetFavoriteEvents(Parent).Num()));

			FString Error = CaptureError(*TestRunner, TEXT("is already a favorite"), [EditorSubsystem, Parent]() { EditorSubsystem->AddFavoriteEvent(Parent, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("see GetFavoriteEvents"))));

			Error = CaptureError(*TestRunner, TEXT("AddFavoriteEvent: '"), [EditorSubsystem, Parent]() { EditorSubsystem->AddFavoriteEvent(Parent, "Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing'"))));

			EditorSubsystem->RemoveFavoriteEvent(Parent, PlayEventName);
			EditorSubsystem->RemoveFavoriteEvent(Child, HitEventName);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetFavoriteEvents(Parent).IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("isn't a favorite"), [EditorSubsystem, Parent]() { EditorSubsystem->RemoveFavoriteEvent(Parent, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("RemoveFavoriteEvent"))));

			Error = CaptureError(*TestRunner, TEXT("RemoveFavoriteEvent: '"), [EditorSubsystem, Parent]() { EditorSubsystem->RemoveFavoriteEvent(Parent, "Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing'"))));

			Error = CaptureError(*TestRunner, TEXT("AddFavoriteEvent: Collection must not be null"), [EditorSubsystem]() { EditorSubsystem->AddFavoriteEvent(nullptr, PlayEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("RemoveFavoriteEvent: Collection must not be null"), [EditorSubsystem]() { EditorSubsystem->RemoveFavoriteEvent(nullptr, PlayEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("GetFavoriteEvents: Collection must not be null"), [EditorSubsystem]() { EditorSubsystem->GetFavoriteEvents(nullptr); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));
		}

		TEST_METHOD(ViewSettingsRoundTrip)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>();
			ASSERT_THAT(IsNotNull(EditorSubsystem));

			UScriptStruct* PlaySource = FSubsonicEventAction_GeneratorSourcePlay::StaticStruct();
			const ESubsonicEventPickerOrganization OrganizationBefore = EditorSubsystem->GetEventPickerOrganization();
			const ESubsonicActionEventViewMode ViewModeBefore = EditorSubsystem->GetActionEventViewMode(PlaySource);
			ON_SCOPE_EXIT
			{
				EditorSubsystem->SetEventPickerOrganization(OrganizationBefore);
				EditorSubsystem->SetActionEventViewMode(PlaySource, ViewModeBefore);
			};

			EditorSubsystem->SetEventPickerOrganization(ESubsonicEventPickerOrganization::Folder);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetEventPickerOrganization() == ESubsonicEventPickerOrganization::Folder));
			EditorSubsystem->SetEventPickerOrganization(ESubsonicEventPickerOrganization::Composition);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetEventPickerOrganization() == ESubsonicEventPickerOrganization::Composition));

			EditorSubsystem->SetActionEventViewMode(PlaySource, ESubsonicActionEventViewMode::Advanced);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetActionEventViewMode(PlaySource) == ESubsonicActionEventViewMode::Advanced));
			EditorSubsystem->SetActionEventViewMode(PlaySource, ESubsonicActionEventViewMode::Simple);
			ASSERT_THAT(IsTrue(EditorSubsystem->GetActionEventViewMode(PlaySource) == ESubsonicActionEventViewMode::Simple));

			FString Error = CaptureError(*TestRunner, TEXT("SetActionEventViewMode: 'None' is not a Subsonic action type"), [EditorSubsystem]()
			{
				EditorSubsystem->SetActionEventViewMode(nullptr, ESubsonicActionEventViewMode::Advanced);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("see GetActionTypes"))));

			Error = CaptureError(*TestRunner, TEXT("GetActionEventViewMode: 'Vector' is not a Subsonic action type"), [EditorSubsystem]()
			{
				EditorSubsystem->GetActionEventViewMode(TBaseStructure<FVector>::Get());
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("see GetActionTypes"))));
		}

		TEST_METHOD(CopyActionsAcrossCollectionsMatchesPasteOfActions)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Source = MakeCollectionWithBoundPlay(*Subsystem);

			// Each target holds Footsteps as a parameter, so the copied audio object must take another name, and holds no Gain,
			// so the copied binding has no parameter to read.
			USubsonicEventCollection* ScriptTarget = MakeCollection();
			USubsonicEventCollection* EditorTarget = MakeCollection();
			for (USubsonicEventCollection* Target : { ScriptTarget, EditorTarget })
			{
				AddFloatParameter(*Target, FootstepsName);
				Subsystem->AddEvent(Target, HitEventName);
				Subsystem->AddAction(Target, HitEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			}
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			TestRunner->AddExpectedMessagePlain(TEXT("Subsonic: removed the binding from property"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			const TArray<FSubsonicRemovedBinding> Removed = Subsystem->CopyActions(Source, PlayEventName, { 0 }, ScriptTarget, HitEventName, 0);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));
			ASSERT_THAT(AreEqual(1, Removed.Num()));
			ASSERT_THAT(IsTrue(Removed[0].Collection.Get() == ScriptTarget));
			ASSERT_THAT(AreEqual(HitEventName, Removed[0].EventName));
			ASSERT_THAT(AreEqual(0, Removed[0].ActionIndex));
			ASSERT_THAT(AreEqual(VolumePath, Removed[0].PropertyPath));
			ASSERT_THAT(AreEqual(GainName, Removed[0].ParameterName));

			// The steps of the editor's copy and paste (FEventCollectionEditor::CopySelection and PasteActions).
			const Core::FSubsonicEvent* SourceEvent = Source->GetDefinition().FindEffectiveEvent(PlayEventName);
			ASSERT_THAT(IsNotNull(SourceEvent));
			ASSERT_THAT(IsFalse(SourceEvent->GetActionCollection().IsEmpty()));
			const TArray<Core::FSubsonicEventActionDefinition> Clipboard = { SourceEvent->GetActionCollection()[0] };
			const Core::FEventHandle EditorHandle { .Collection = EditorTarget->GetHandle(), .EventName = HitEventName };
			TransactEventCollection(INVTEXT("Paste actions"), *EditorTarget, [EditorTarget, &EditorHandle, &Clipboard](Core::FSubsonicEventCollectionDefinition& Definition)
			{
				EventCollectionEdits::PasteActions(*EditorTarget, Definition, EditorHandle, 0, Clipboard);
				Definition.RemoveStaleBindings(EditorTarget->GetHandle());
				Definition.BindAllParameters();
			});

			const FSubsonicEventCollectionDescription ScriptDescription = Subsystem->DescribeEventCollection(ScriptTarget);
			const FSubsonicEventCollectionDescription EditorDescription = Subsystem->DescribeEventCollection(EditorTarget);
			const FSubsonicEventDescription* ScriptEvent = FindEvent(ScriptDescription, HitEventName);
			const FSubsonicEventDescription* EditorEvent = FindEvent(EditorDescription, HitEventName);
			ASSERT_THAT(IsNotNull(ScriptEvent));
			ASSERT_THAT(IsNotNull(EditorEvent));
			ASSERT_THAT(AreEqual(2, ScriptEvent->Actions.Num()));
			ASSERT_THAT(AreEqual(EditorEvent->Actions.Num(), ScriptEvent->Actions.Num()));

			const FSubsonicActionDescription& ScriptAction = ScriptEvent->Actions[0];
			const FSubsonicActionDescription& EditorAction = EditorEvent->Actions[0];
			ASSERT_THAT(IsTrue(ScriptAction.Type.Get() == FSubsonicEventAction_GeneratorSourcePlay::StaticStruct()));
			ASSERT_THAT(IsTrue(ScriptAction.Properties.OrderIndependentCompareEqual(EditorAction.Properties)));
			ASSERT_THAT(IsTrue(ScriptAction.Bindings.OrderIndependentCompareEqual(EditorAction.Bindings)));
			ASSERT_THAT(IsNull(ScriptAction.Bindings.Find(VolumePath)));
			ASSERT_THAT(AreEqual(1, ScriptAction.AudioHandles.Num()));
			ASSERT_THAT(AreEqual(1, EditorAction.AudioHandles.Num()));
			ASSERT_THAT(AreEqual(EditorAction.AudioHandles[0].HandleName, ScriptAction.AudioHandles[0].HandleName));
			ASSERT_THAT(IsFalse(ScriptAction.AudioHandles[0].HandleName == FootstepsName));

			// The source keeps its action and binding.
			const FSubsonicEventCollectionDescription SourceDescription = Subsystem->DescribeEventCollection(Source);
			const FSubsonicEventDescription* SourcePlay = FindEvent(SourceDescription, PlayEventName);
			ASSERT_THAT(IsNotNull(SourcePlay));
			ASSERT_THAT(AreEqual(1, SourcePlay->Actions.Num()));
			ASSERT_THAT(IsNotNull(SourcePlay->Actions[0].Bindings.Find(VolumePath)));

			// The editor's paste is on the buffer after the script's copy.
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			const FSubsonicEventCollectionDescription UndoneDescription = Subsystem->DescribeEventCollection(ScriptTarget);
			const FSubsonicEventDescription* Undone = FindEvent(UndoneDescription, HitEventName);
			ASSERT_THAT(IsNotNull(Undone));
			ASSERT_THAT(AreEqual(1, Undone->Actions.Num()));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			const FSubsonicEventCollectionDescription RedoneDescription = Subsystem->DescribeEventCollection(ScriptTarget);
			const FSubsonicEventDescription* Redone = FindEvent(RedoneDescription, HitEventName);
			ASSERT_THAT(IsNotNull(Redone));
			ASSERT_THAT(AreEqual(2, Redone->Actions.Num()));
		}

		TEST_METHOD(CopyActionsWithinACollectionKeepsBindingsAndAppends)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Collection = MakeCollectionWithBoundPlay(*Subsystem);
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			// Copied in the order given, and appended for -1.
			const TArray<FSubsonicRemovedBinding> Removed = Subsystem->CopyActions(Collection, PlayEventName, { 1, 0 }, Collection, PlayEventName);
			ASSERT_THAT(IsTrue(Removed.IsEmpty()));
			const FSubsonicEventCollectionDescription PlayDescription = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicEventDescription* Play = FindEvent(PlayDescription, PlayEventName);
			ASSERT_THAT(IsNotNull(Play));
			ASSERT_THAT(AreEqual(4, Play->Actions.Num()));
			ASSERT_THAT(IsTrue(Play->Actions[2].Type.Get() == FSubsonicEventAction_GeneratorSourceStop::StaticStruct()));
			ASSERT_THAT(IsTrue(Play->Actions[3].Type.Get() == FSubsonicEventAction_GeneratorSourcePlay::StaticStruct()));
			ASSERT_THAT(AreEqual(GainName, Play->Actions[3].Bindings.FindRef(VolumePath)));
			ASSERT_THAT(IsFalse(Play->Actions[3].AudioHandles.IsEmpty()));
			ASSERT_THAT(AreEqual(FootstepsName, Play->Actions[3].AudioHandles[0].HandleName));
		}

		TEST_METHOD(CopyActionsCopiesAnInheritedEventsActionsAndRefusesBadArguments)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			USubsonicEventCollection* Parent = MakeCollectionWithBoundPlay(*Subsystem);
			USubsonicEventCollection* Child = MakeCollection();
			Subsystem->AddParent(Child, Parent);
			Subsystem->AddEvent(Child, HitEventName);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			FString Error = CaptureError(*TestRunner, TEXT("CopyActions: event 'Play' is inherited from"), [this, Child]() { Subsystem->CopyActions(Child, PlayEventName, { 0 }, Child, PlayEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("call OverrideInheritedEvent"))));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: ActionIndex 0 is out of range; event 'Hit' has no actions"), [this, Child]() { Subsystem->CopyActions(Child, HitEventName, { 0 }, Child, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: ActionIndex 3 is out of range for event 'Play'"), [this, Child]() { Subsystem->CopyActions(Child, PlayEventName, { 0, 3 }, Child, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: ActionIndices must name at least one action"), [this, Child]() { Subsystem->CopyActions(Child, PlayEventName, {}, Child, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: TargetIndex 2 is out of range for event 'Hit'"), [this, Child]() { Subsystem->CopyActions(Child, PlayEventName, { 0 }, Child, HitEventName, 2); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("from 0 to 0, or -1 to append"))));

			Error = CaptureError(*TestRunner, TEXT("has no event 'Missing'"), [this, Child]() { Subsystem->CopyActions(Child, "Missing", { 0 }, Child, HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("CopyActions"))));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: Source must not be null"), [this, Child]() { Subsystem->CopyActions(nullptr, PlayEventName, { 0 }, Child, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("CopyActions: Target must not be null"), [this, Child]() { Subsystem->CopyActions(Child, PlayEventName, { 0 }, nullptr, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));

			// An inherited event's actions copy; the parent's Gain drives the binding.
			const TArray<FSubsonicRemovedBinding> Removed = Subsystem->CopyActions(Child, PlayEventName, { 0 }, Child, HitEventName);
			ASSERT_THAT(IsTrue(Removed.IsEmpty()));
			const FSubsonicEventCollectionDescription HitDescription = Subsystem->DescribeEventCollection(Child);
			const FSubsonicEventDescription* Hit = FindEvent(HitDescription, HitEventName);
			ASSERT_THAT(IsNotNull(Hit));
			ASSERT_THAT(AreEqual(1, Hit->Actions.Num()));
			ASSERT_THAT(AreEqual(GainName, Hit->Actions[0].Bindings.FindRef(VolumePath)));
		}

		TEST_METHOD(CopyEventKeepsANameThatOnlySanitizesLikeAnotherEvent)
		{
			using namespace EventCollectionEditorSubsystemStructureTestPrivate;

			// "Hit Me" and "Hit_Me" are different events, so a copy of one needs no suffix for the other.
			USubsonicEventCollection* Source = MakeCollection();
			Subsystem->AddEvent(Source, "Hit_Me");
			USubsonicEventCollection* Target = MakeCollection();
			Subsystem->AddEvent(Target, "Hit Me");
			ASSERT_THAT(AreEqual(FName("Hit_Me"), Subsystem->CopyEvent(Source, "Hit_Me", Target)));
			ASSERT_THAT(AreEqual(FName("Hit Me"), EventCollectionEdits::MakeUniqueEventName(Source->GetDefinition(), "Hit Me")));

			// A parameter of the bag name still takes it, as events and parameters share one namespace.
			USubsonicEventCollection* ParameterTarget = MakeCollection();
			AddFloatParameter(*ParameterTarget, "Hit_Me");
			ASSERT_THAT(AreEqual(FName("Hit Me_1"), EventCollectionEdits::MakeUniqueEventName(ParameterTarget->GetDefinition(), "Hit Me")));
		}
	};
} // namespace UE::Subsonic::Editor::Test
