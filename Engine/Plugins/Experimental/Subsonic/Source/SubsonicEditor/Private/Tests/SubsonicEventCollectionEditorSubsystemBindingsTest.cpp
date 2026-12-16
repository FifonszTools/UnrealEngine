// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Blueprint/ScriptExceptionCapture.h"
#include "CQTest.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "MetasoundSource.h"
#include "ScopedTransaction.h"
#include "Sound/SoundWave.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicPropertyBindingExtension.h"
#include "SubsonicSoundContainer.h"
#include "Tests/SubsonicEditorTestMetaSounds.h"
#include "Tests/SubsonicEditorTestTransactions.h"
#include "UObject/Package.h"


namespace UE::Subsonic::Editor::Test
{
	namespace EventCollectionEditorSubsystemBindingsTestPrivate
	{
		const FName PlayEventName = "Play";
		const FName StopEventName = "Stop";
		const FName GainName = "Gain";
		const FName LevelName = "Level";
		const FName ReleaseTimeName = "ReleaseTime";
		const FName VolumePath = "Context.Sound.Container.SoundData[0].EntryData.Volume";
		const FName StopTimePath = "Context.Sound.Container.SoundData[0].EntryData.StopTime";
		const FName SharedVolumePath = "Context.Sound.Container.ContainerData.Volume";
		const FName WavePath = "Context.Sound.Container.SoundData[0].SoundWave";
		const FName SoundsPath = "Context.Sound.Container";
		const FName SoundsName = "Sounds";
		const FName WaveName = "Wave";

		// AddParameter for a test that doesn't check the bindings it removes.
		FName AddTestParameter(USubsonicEventCollectionEditorSubsystem& Subsystem, USubsonicEventCollection* Collection, FName EventName, FName Name, EPropertyBagPropertyType Type, UObject* TypeObject = nullptr, bool bIsPublic = false, EPropertyBagContainerType ContainerType = EPropertyBagContainerType::None)
		{
			TArray<FSubsonicRemovedBinding> RemovedBindings;
			return Subsystem.AddParameter(Collection, EventName, Name, Type, RemovedBindings, TypeObject, bIsPublic, ContainerType);
		}

		// RenameParameter for a test that doesn't check the bindings it removes.
		FName RenameTestParameter(USubsonicEventCollectionEditorSubsystem& Subsystem, USubsonicEventCollection* Collection, FName EventName, FName Name, FName NewName)
		{
			TArray<FSubsonicRemovedBinding> RemovedBindings;
			return Subsystem.RenameParameter(Collection, EventName, Name, NewName, RemovedBindings);
		}

		// Transactional; Modify records nothing without it.
		USubsonicEventCollection* MakeCollection()
		{
			return NewObject<USubsonicEventCollection>(GetTransientPackage(), NAME_None, RF_Transactional);
		}

		const FSubsonicActionDescription* FindAction(const FSubsonicEventCollectionDescription& Description, FName EventName, int32 ActionIndex)
		{
			const FSubsonicEventDescription* Event = Description.Events.FindByPredicate([EventName](const FSubsonicEventDescription& Candidate) { return Candidate.Name == EventName; });
			const bool bHasAction = Event && Event->Actions.IsValidIndex(ActionIndex);
			return bHasAction ? &Event->Actions[ActionIndex] : nullptr;
		}

		// The value DescribeEventCollection exports for a property, read as a number.
		float GetNumber(USubsonicEventCollectionEditorSubsystem& Subsystem, USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyName)
		{
			const FSubsonicEventCollectionDescription Description = Subsystem.DescribeEventCollection(Collection);
			const FSubsonicActionDescription* Action = FindAction(Description, EventName, ActionIndex);
			const FString* Value = Action ? Action->Properties.Find(PropertyName) : nullptr;
			return Value ? FCString::Atof(**Value) : -1.0f;
		}

		FName GetBinding(USubsonicEventCollectionEditorSubsystem& Subsystem, USubsonicEventCollection* Collection, FName EventName, int32 ActionIndex, FName PropertyPath)
		{
			const FSubsonicEventCollectionDescription Description = Subsystem.DescribeEventCollection(Collection);
			const FSubsonicActionDescription* Action = FindAction(Description, EventName, ActionIndex);
			// A missing action reads as no name a test expects, unbound included.
			return Action ? Action->Bindings.FindRef(PropertyPath) : FName(TEXT("<no action>"));
		}

		// A collection with a public Float collection parameter Gain of 0.25 and an event Play of one Stop Source action.
		USubsonicEventCollection* MakeStopCollection(USubsonicEventCollectionEditorSubsystem& Subsystem)
		{
			USubsonicEventCollection* Collection = MakeCollection();
			AddTestParameter(Subsystem, Collection, NAME_None, GainName, EPropertyBagPropertyType::Float, nullptr, true /* bIsPublic */);
			Subsystem.SetParameterValue(Collection, NAME_None, GainName, TEXT("0.25"));
			Subsystem.AddEvent(Collection, PlayEventName);
			Subsystem.AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			return Collection;
		}

		// A collection whose event Play holds one Play Source, with public collection parameters for what it binds: Gain, a
		// Float, Wave, a Sound Wave, and Sounds, a whole sound container.
		USubsonicEventCollection* MakePlaySourceCollection(USubsonicEventCollectionEditorSubsystem& Subsystem)
		{
			USubsonicEventCollection* Collection = MakeCollection();
			AddTestParameter(Subsystem, Collection, NAME_None, GainName, EPropertyBagPropertyType::Float, nullptr, true /* bIsPublic */);
			Subsystem.SetParameterValue(Collection, NAME_None, GainName, TEXT("-3.0"));
			AddTestParameter(Subsystem, Collection, NAME_None, WaveName, EPropertyBagPropertyType::Object, USoundWave::StaticClass(), true /* bIsPublic */);
			AddTestParameter(Subsystem, Collection, NAME_None, SoundsName, EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct(), true /* bIsPublic */);
			Subsystem.AddEvent(Collection, PlayEventName);
			Subsystem.AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			return Collection;
		}

		bool ContainsRemoved(const TArray<FSubsonicRemovedBinding>& Removed, FName PropertyPath, FName ParameterName)
		{
			return Removed.ContainsByPredicate([PropertyPath, ParameterName](const FSubsonicRemovedBinding& Binding)
			{
				return Binding.PropertyPath == PropertyPath && Binding.ParameterName == ParameterName;
			});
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
	} // namespace EventCollectionEditorSubsystemBindingsTestPrivate

	TEST_CLASS_WITH_FLAGS(EventCollectionEditorSubsystemBindingsTest, "Audio.Subsonic.Editor",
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

		TEST_METHOD(BindAndUnbindRoundTripThroughDescribe)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Collection = MakeStopCollection(*Subsystem);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();

			Subsystem->BindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName, GainName);
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName)));
			ASSERT_THAT(IsNear(0.25f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));

			// The bound property follows its parameter's value.
			Subsystem->SetParameterValue(Collection, NAME_None, GainName, TEXT("0.5"));
			ASSERT_THAT(IsNear(0.5f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));

			// Binding the parameter it is bound to already changes nothing.
			const int32 BoundCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->BindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName, GainName);
			ASSERT_THAT(AreEqual(BoundCount, TransactionBuffer->GetUndoableTransactionCount()));

			// Unbinding keeps the value the binding gave it.
			Subsystem->UnbindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName);
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName).IsNone()));
			ASSERT_THAT(IsNear(0.5f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));
			ASSERT_THAT(AreEqual(TransactionCount + 3, TransactionBuffer->GetUndoableTransactionCount()));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName)));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName).IsNone()));
			ASSERT_THAT(IsNear(0.0f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));

			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName)));
			ASSERT_THAT(IsNear(0.25f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName).IsNone()));
		}

		TEST_METHOD(BindReadsEventCollectionAndInheritedParameters)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			AddTestParameter(*Subsystem, Parent, NAME_None, LevelName, EPropertyBagPropertyType::Double, nullptr, true /* bIsPublic */);
			Subsystem->SetParameterValue(Parent, NAME_None, LevelName, TEXT("0.75"));

			USubsonicEventCollection* Collection = MakeStopCollection(*Subsystem);
			Collection->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			AddTestParameter(*Subsystem, Collection, PlayEventName, "Fade", EPropertyBagPropertyType::Float);
			Subsystem->SetParameterValue(Collection, PlayEventName, "Fade", TEXT("0.125"));

			Subsystem->BindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName, GainName);
			Subsystem->BindActionProperty(Collection, PlayEventName, 1, ReleaseTimeName, "Fade");
			Subsystem->BindActionProperty(Collection, PlayEventName, 2, ReleaseTimeName, LevelName);

			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName)));
			ASSERT_THAT(AreEqual(FName("Fade"), GetBinding(*Subsystem, Collection, PlayEventName, 1, ReleaseTimeName)));
			ASSERT_THAT(AreEqual(LevelName, GetBinding(*Subsystem, Collection, PlayEventName, 2, ReleaseTimeName)));
			ASSERT_THAT(IsNear(0.25f, GetNumber(*Subsystem, Collection, PlayEventName, 0, ReleaseTimeName), 0.001f));
			ASSERT_THAT(IsNear(0.125f, GetNumber(*Subsystem, Collection, PlayEventName, 1, ReleaseTimeName), 0.001f));
			ASSERT_THAT(IsNear(0.75f, GetNumber(*Subsystem, Collection, PlayEventName, 2, ReleaseTimeName), 0.001f));

			// A nested path binds as SetActionProperty addresses it.
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->BindActionProperty(Collection, PlayEventName, 3, VolumePath, GainName);
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 3, VolumePath)));
		}

		TEST_METHOD(BindMatchesTheBindingMenuPick)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Scripted = MakeStopCollection(*Subsystem);
			Subsystem->BindActionProperty(Scripted, PlayEventName, 0, ReleaseTimeName, GainName);

			// The pick the Inspector's binding menu makes (see FSubsonicPropertyBindingExtension::AddParamBinding).
			USubsonicEventCollection* Picked = MakeStopCollection(*Subsystem);
			{
				FScopedTransaction Transaction(INVTEXT("Pick"));
				Picked->Modify();
				Core::FSubsonicEventCollectionDefinition& Definition = Picked->GetMutableDefinition();
				const Core::FActionHandle ActionHandle { .Event = { .Collection = Picked->GetHandle(), .EventName = PlayEventName }, .Index = 0 };
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
				ASSERT_THAT(IsNotNull(ActionDefinition));
				Core::FSubsonicEventActionBase* ActionBase = ActionDefinition->GetMutableActionBase();
				ASSERT_THAT(IsNotNull(ActionBase));
				EventCollectionEdits::BindActionProperty(Definition, PlayEventName, *ActionBase, *FSubsonicEventAction_GeneratorSourceStop::StaticStruct(), GainName, ReleaseTimeName);
			}

			const FSubsonicEventCollectionDescription ScriptedDescription = Subsystem->DescribeEventCollection(Scripted);
			const FSubsonicEventCollectionDescription PickedDescription = Subsystem->DescribeEventCollection(Picked);
			const FSubsonicActionDescription* ScriptedAction = FindAction(ScriptedDescription, PlayEventName, 0);
			const FSubsonicActionDescription* PickedAction = FindAction(PickedDescription, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(ScriptedAction));
			ASSERT_THAT(IsNotNull(PickedAction));
			ASSERT_THAT(IsTrue(ScriptedAction->Bindings.OrderIndependentCompareEqual(PickedAction->Bindings)));
			ASSERT_THAT(IsTrue(ScriptedAction->Properties.OrderIndependentCompareEqual(PickedAction->Properties)));
		}

		TEST_METHOD(BindRefusesWhatTheBindingMenuDoesNotOffer)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, StopEventName);
			Subsystem->AddAction(Parent, StopEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			USubsonicEventCollection* Collection = MakeStopCollection(*Subsystem);
			Collection->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));
			AddTestParameter(*Subsystem, Collection, NAME_None, "Flag", EPropertyBagPropertyType::Bool);
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, TEXT("Source_01"));

			// 1: a Play Source, whose container is bound whole; 2: a Play Source of a MetaSound that plays until stopped, which
			// hides Trigger Mode.
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourcePlay::StaticStruct());
			UMetaSoundSource* EndlessMetaSound = MakeTestMetaSound(/*bIsOneShot*/ false);
			ASSERT_THAT(IsNotNull(EndlessMetaSound));
			Subsystem->SetMetaSound(Collection, PlayEventName, 2, EndlessMetaSound);
			Core::FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			const Core::FEventHandle EventHandle { .Collection = Collection->GetHandle(), .EventName = PlayEventName };
			Core::FSubsonicEventActionDefinition* SoundsAction = Definition.FindMutableAction({ .Event = EventHandle, .Index = 1 });
			ASSERT_THAT(IsNotNull(SoundsAction));
			Core::FSubsonicEventActionBase* SoundsActionBase = SoundsAction->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(SoundsActionBase));
			SoundsActionBase->AddPropertyBinding("Sounds", "Context.Sound.Container");

			// 3: an empty action.
			Definition.AddAction(EventHandle, INDEX_NONE);

			struct FRefusedCase
			{
				FName EventName;
				int32 ActionIndex;
				FName PropertyPath;
				FName ParameterName;
				const TCHAR* Expected;
			};
			const TArray<FRefusedCase> Cases = {
				{ PlayEventName, 0, "Handle", GainName, TEXT("'Handle' is an audio handle; set it with SetActionAudioHandle") },
				{ PlayEventName, 0, "Handle.Tags", GainName, TEXT("'Handle.Tags' is inside the audio handle 'Handle'") },
				{ PlayEventName, 0, "bOverrideReleaseTime", GainName, TEXT("'bOverrideReleaseTime' can't be bound, as 'bOverrideReleaseTime' is marked NoBinding") },
				{ PlayEventName, 0, "Nope", GainName, TEXT("has no editable property 'Nope'") },
				{ PlayEventName, 1, "Context.Nope", GainName, TEXT("has no property at 'Context.Nope'") },
				{ PlayEventName, 2, "Context.SourceParameters.ParameterInfo", GainName, TEXT("as 'Context.SourceParameters.ParameterInfo' is read-only") },
				{ PlayEventName, 1, "Context.Sound.Container.SoundData[00].EntryData.Volume", GainName, TEXT("must index arrays with plain numbers") },
				{ PlayEventName, 1, VolumePath, GainName, TEXT("is inside 'Context.Sound.Container', which is bound to parameter 'Sounds'; call UnbindActionProperty") },
				{ PlayEventName, 2, "TriggerMode", GainName, TEXT("'TriggerMode' is hidden while the action is set up as it is") },
				{ PlayEventName, 3, ReleaseTimeName, GainName, TEXT("action 3 of event 'Play' failed to load") },
				{ PlayEventName, 0, ReleaseTimeName, NAME_None, TEXT("ParameterName must not be None; to remove a binding, call UnbindActionProperty") },
				{ PlayEventName, 0, ReleaseTimeName, "Missing", TEXT("event 'Play' has no parameter 'Missing'") },
				{ PlayEventName, 0, ReleaseTimeName, "Flag", TEXT("parameter 'Flag' is a bool, which can't drive 'ReleaseTime', a float") },
				{ PlayEventName, 0, ReleaseTimeName, "Source_01", TEXT("'Source_01' is an audio object, not a parameter") },
				{ PlayEventName, 9, ReleaseTimeName, GainName, TEXT("ActionIndex 9 is out of range") },
				{ "Missing", 0, ReleaseTimeName, GainName, TEXT("has no event 'Missing'") },
				{ StopEventName, 0, ReleaseTimeName, GainName, TEXT("call OverrideInheritedEvent to edit it") }
			};

			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			for (const FRefusedCase& Case : Cases)
			{
				const FString Error = CaptureError(*TestRunner, Case.Expected, [this, Collection, &Case]()
				{
					Subsystem->BindActionProperty(Collection, Case.EventName, Case.ActionIndex, Case.PropertyPath, Case.ParameterName);
				});
				ASSERT_THAT(IsTrue(Error.Contains(Case.Expected)));
			}
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));

			const FString Error = CaptureError(*TestRunner, TEXT("Collection must not be null"), [this]()
			{
				Subsystem->BindActionProperty(nullptr, PlayEventName, 0, ReleaseTimeName, GainName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("Collection must not be null"))));
		}

		TEST_METHOD(BindingABoundWaveToAnotherParameterReplacesItsBinding)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Collection = MakePlaySourceCollection(*Subsystem);
			const FName OtherWaveName = "OtherWave";
			AddTestParameter(*Subsystem, Collection, NAME_None, OtherWaveName, EPropertyBagPropertyType::Object, USoundWave::StaticClass(), true /* bIsPublic */);
			Subsystem->BindActionProperty(Collection, PlayEventName, 0, WavePath, WaveName);
			const TArray<FSubsonicRemovedBinding> Replaced = Subsystem->BindActionProperty(Collection, PlayEventName, 0, WavePath, OtherWaveName);
			// The same path's binding changes; only bindings on other paths count as replaced.
			ASSERT_THAT(IsTrue(Replaced.IsEmpty()));
			ASSERT_THAT(AreEqual(OtherWaveName, GetBinding(*Subsystem, Collection, PlayEventName, 0, WavePath)));
		}

		TEST_METHOD(BindSoundsAndWavesAsTheCardDoes)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Collection = MakePlaySourceCollection(*Subsystem);
			TArray<FSubsonicRemovedBinding> Replaced = Subsystem->BindActionProperty(Collection, PlayEventName, 0, VolumePath, GainName);
			ASSERT_THAT(IsTrue(Replaced.IsEmpty()));
			Replaced = Subsystem->BindActionProperty(Collection, PlayEventName, 0, SharedVolumePath, GainName);
			ASSERT_THAT(IsTrue(Replaced.IsEmpty()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, VolumePath)));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, SharedVolumePath)));

			// A wave's binding holds its entry's values at their defaults, so it replaces the binding on the entry's volume.
			Replaced = Subsystem->BindActionProperty(Collection, PlayEventName, 0, WavePath, WaveName);
			ASSERT_THAT(AreEqual(1, Replaced.Num()));
			ASSERT_THAT(IsTrue(ContainsRemoved(Replaced, VolumePath, GainName)));
			ASSERT_THAT(AreEqual(Collection, Replaced[0].Collection.Get()));
			ASSERT_THAT(AreEqual(PlayEventName, Replaced[0].EventName));
			ASSERT_THAT(AreEqual(0, Replaced[0].ActionIndex));
			ASSERT_THAT(AreEqual(WaveName, GetBinding(*Subsystem, Collection, PlayEventName, 0, WavePath)));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, VolumePath).IsNone()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, SharedVolumePath)));

			// The sounds' binding supplies everything in them, so it replaces every binding inside.
			Replaced = Subsystem->BindActionProperty(Collection, PlayEventName, 0, SoundsPath, SoundsName);
			ASSERT_THAT(AreEqual(2, Replaced.Num()));
			ASSERT_THAT(IsTrue(ContainsRemoved(Replaced, WavePath, WaveName)));
			ASSERT_THAT(IsTrue(ContainsRemoved(Replaced, SharedVolumePath, GainName)));
			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicActionDescription* Action = FindAction(Description, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(Action));
			ASSERT_THAT(AreEqual(1, Action->Bindings.Num()));
			ASSERT_THAT(AreEqual(SoundsName, Action->Bindings.FindRef(SoundsPath)));

			// Undo restores what each binding replaced, and redo replaces it again.
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(AreEqual(WaveName, GetBinding(*Subsystem, Collection, PlayEventName, 0, WavePath)));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, SharedVolumePath)));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, SoundsPath).IsNone()));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Collection, PlayEventName, 0, VolumePath)));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, WavePath).IsNone()));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(AreEqual(SoundsName, GetBinding(*Subsystem, Collection, PlayEventName, 0, SoundsPath)));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, SharedVolumePath).IsNone()));

			// Unbinding the sounds leaves the action with no binding.
			Subsystem->UnbindActionProperty(Collection, PlayEventName, 0, SoundsPath);
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, SoundsPath).IsNone()));
		}

		TEST_METHOD(BindSoundsMatchesTheCardsBind)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Scripted = MakePlaySourceCollection(*Subsystem);
			Subsystem->BindActionProperty(Scripted, PlayEventName, 0, SharedVolumePath, GainName);
			Subsystem->BindActionProperty(Scripted, PlayEventName, 0, WavePath, WaveName);
			Subsystem->BindActionProperty(Scripted, PlayEventName, 0, SoundsPath, SoundsName);

			// The edits the card's knob, wave and sounds binds make (see SSubsonicPlayActionCard's BindValue and SetPathBinding).
			USubsonicEventCollection* Picked = MakePlaySourceCollection(*Subsystem);
			{
				FScopedTransaction Transaction(INVTEXT("Pick"));
				Picked->Modify();
				Core::FSubsonicEventCollectionDefinition& Definition = Picked->GetMutableDefinition();
				const Core::FActionHandle ActionHandle { .Event = { .Collection = Picked->GetHandle(), .EventName = PlayEventName }, .Index = 0 };
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
				ASSERT_THAT(IsNotNull(ActionDefinition));
				Core::FSubsonicEventActionBase* ActionBase = ActionDefinition->GetMutableActionBase();
				ASSERT_THAT(IsNotNull(ActionBase));
				const UScriptStruct& ActionStruct = *FSubsonicEventAction_GeneratorSourcePlay::StaticStruct();
				ASSERT_THAT(IsFalse(EventCollectionEdits::IsSoundContainerPath(*ActionBase, ActionStruct, SharedVolumePath)));
				ASSERT_THAT(IsTrue(EventCollectionEdits::IsSoundContainerPath(*ActionBase, ActionStruct, WavePath)));
				ASSERT_THAT(IsTrue(EventCollectionEdits::IsSoundContainerPath(*ActionBase, ActionStruct, SoundsPath)));
				EventCollectionEdits::BindActionProperty(Definition, PlayEventName, *ActionBase, ActionStruct, GainName, SharedVolumePath);
				EventCollectionEdits::BindSoundContainerPath(Definition, PlayEventName, *ActionBase, ActionStruct, WaveName, WavePath);
				EventCollectionEdits::BindSoundContainerPath(Definition, PlayEventName, *ActionBase, ActionStruct, SoundsName, SoundsPath);
			}

			const FSubsonicEventCollectionDescription ScriptedDescription = Subsystem->DescribeEventCollection(Scripted);
			const FSubsonicEventCollectionDescription PickedDescription = Subsystem->DescribeEventCollection(Picked);
			const FSubsonicActionDescription* ScriptedAction = FindAction(ScriptedDescription, PlayEventName, 0);
			const FSubsonicActionDescription* PickedAction = FindAction(PickedDescription, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(ScriptedAction));
			ASSERT_THAT(IsNotNull(PickedAction));
			ASSERT_THAT(IsTrue(ScriptedAction->Bindings.OrderIndependentCompareEqual(PickedAction->Bindings)));
			ASSERT_THAT(IsTrue(ScriptedAction->Properties.OrderIndependentCompareEqual(PickedAction->Properties)));
		}

		TEST_METHOD(BindRefusesWhatTheCardDoesNotOffer)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Collection = MakePlaySourceCollection(*Subsystem);
			const FName SourceName = "Source";
			AddTestParameter(*Subsystem, Collection, NAME_None, SourceName, EPropertyBagPropertyType::Object, UMetaSoundSource::StaticClass(), true /* bIsPublic */);
			Subsystem->BindActionProperty(Collection, PlayEventName, 0, WavePath, WaveName);

			// An entry's values stay at their defaults while its wave is bound.
			FString Error = CaptureError(*TestRunner, TEXT("stays at its default while the entry's wave is bound to parameter 'Wave'"), [this, Collection]()
			{
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, VolumePath, GainName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("stays at its default while the entry's wave is bound to parameter 'Wave'"))));

			// A loop never reaches an entry's stop time, so the stop time takes no binding.
			Subsystem->UnbindActionProperty(Collection, PlayEventName, 0, WavePath);
			Subsystem->SetActionProperty(Collection, PlayEventName, 0, "Context.Sound.Container.PlaybackMode", TEXT("Loop"));
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Error = CaptureError(*TestRunner, TEXT("takes no binding while 'Context.Sound.Container' loops"), [this, Collection]()
			{
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, StopTimePath, GainName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("takes no binding while 'Context.Sound.Container' loops"))));

			// The sounds take only a sound container.
			Error = CaptureError(*TestRunner, TEXT("parameter 'Gain' is a float, which can't drive 'Context.Sound.Container'"), [this, Collection]()
			{
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, SoundsPath, GainName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("parameter 'Gain' is a float, which can't drive 'Context.Sound.Container'"))));

			// An entry's wave takes exactly a SoundWave, so a MetaSound Source parameter, whose class derives from USoundWave,
			// doesn't drive it, as the binding menu doesn't offer one.
			Error = CaptureError(*TestRunner, TEXT("takes exactly a SoundWave, no subclass"), [this, Collection, SourceName]()
			{
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, WavePath, SourceName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("parameter 'Source' is a TObjectPtr<UMetaSoundSource>, and 'Context.Sound.Container.SoundData[0].SoundWave' takes exactly a SoundWave, no subclass"))));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, StopTimePath).IsNone()));
			ASSERT_THAT(IsTrue(GetBinding(*Subsystem, Collection, PlayEventName, 0, WavePath).IsNone()));
		}

		TEST_METHOD(UnbindRefusesUnboundPropertiesAndAudioHandles)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			Subsystem->AddEvent(Parent, StopEventName);
			Subsystem->AddAction(Parent, StopEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());

			USubsonicEventCollection* Collection = MakeStopCollection(*Subsystem);
			Collection->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Parent));
			Subsystem->SetActionAudioHandle(Collection, PlayEventName, 0, TEXT("Source_01"));

			// 1: an empty action.
			const Core::FEventHandle EventHandle { .Collection = Collection->GetHandle(), .EventName = PlayEventName };
			Collection->GetMutableDefinition().AddAction(EventHandle, INDEX_NONE);

			struct FRefusedCase
			{
				FName EventName;
				int32 ActionIndex;
				FName PropertyPath;
				const TCHAR* Expected;
			};
			const TArray<FRefusedCase> Cases = {
				{ PlayEventName, 0, ReleaseTimeName, TEXT("'ReleaseTime' of action 0 of event 'Play' isn't bound") },
				{ PlayEventName, 0, "Handle", TEXT("'Handle' is an audio handle; set it with SetActionAudioHandle") },
				{ PlayEventName, 1, ReleaseTimeName, TEXT("action 1 of event 'Play' failed to load") },
				{ PlayEventName, 4, ReleaseTimeName, TEXT("ActionIndex 4 is out of range") },
				{ "Missing", 0, ReleaseTimeName, TEXT("has no event 'Missing'") },
				{ StopEventName, 0, ReleaseTimeName, TEXT("call OverrideInheritedEvent to edit it") }
			};

			for (const FRefusedCase& Case : Cases)
			{
				const FString Error = CaptureError(*TestRunner, Case.Expected, [this, Collection, &Case]()
				{
					Subsystem->UnbindActionProperty(Collection, Case.EventName, Case.ActionIndex, Case.PropertyPath);
				});
				ASSERT_THAT(IsTrue(Error.Contains(Case.Expected)));
			}

			const FString Error = CaptureError(*TestRunner, TEXT("Collection must not be null"), [this]()
			{
				Subsystem->UnbindActionProperty(nullptr, PlayEventName, 0, ReleaseTimeName);
			});
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("Collection must not be null"))));

			// The handle stays bound.
			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicActionDescription* Action = FindAction(Description, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(Action));
			ASSERT_THAT(AreEqual(1, Action->AudioHandles.Num()));
			ASSERT_THAT(AreEqual(FName("Source_01"), Action->AudioHandles[0].HandleName));
		}

		TEST_METHOD(DescribeReportsTheLevelEachBindingReads)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Parent = MakeCollection();
			AddTestParameter(*Subsystem, Parent, NAME_None, LevelName, EPropertyBagPropertyType::Double, nullptr, true /* bIsPublic */);
			USubsonicEventCollection* Collection = MakeStopCollection(*Subsystem);
			Subsystem->AddParent(Collection, Parent);
			for (int32 Count = 0; Count < 3; ++Count)
			{
				Subsystem->AddAction(Collection, PlayEventName, FSubsonicEventAction_GeneratorSourceStop::StaticStruct());
			}
			AddTestParameter(*Subsystem, Collection, PlayEventName, "Fade", EPropertyBagPropertyType::Float);
			Subsystem->BindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName, GainName);
			Subsystem->BindActionProperty(Collection, PlayEventName, 1, ReleaseTimeName, "Fade");
			Subsystem->BindActionProperty(Collection, PlayEventName, 2, ReleaseTimeName, LevelName);

			// A binding no parameter drives, as one left behind by an edit outside the editor.
			const Core::FActionHandle StaleHandle { .Event = { .Collection = Collection->GetHandle(), .EventName = PlayEventName }, .Index = 3 };
			Core::FSubsonicEventActionDefinition* StaleDefinition = Collection->GetMutableDefinition().FindMutableAction(StaleHandle);
			ASSERT_THAT(IsNotNull(StaleDefinition));
			Core::FSubsonicEventActionBase* StaleAction = StaleDefinition->GetMutableActionBase();
			ASSERT_THAT(IsNotNull(StaleAction));
			StaleAction->AddPropertyBinding("Missing", ReleaseTimeName);

			const FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			const ESubsonicParameterLevel Expected[] = { ESubsonicParameterLevel::Collection, ESubsonicParameterLevel::Event, ESubsonicParameterLevel::Collection, ESubsonicParameterLevel::None };
			for (int32 ActionIndex = 0; ActionIndex < UE_ARRAY_COUNT(Expected); ++ActionIndex)
			{
				const FSubsonicActionDescription* Action = FindAction(Description, PlayEventName, ActionIndex);
				ASSERT_THAT(IsNotNull(Action));
				const ESubsonicParameterLevel* Level = Action->BindingLevels.Find(ReleaseTimeName);
				ASSERT_THAT(IsNotNull(Level));
				ASSERT_THAT(IsTrue(*Level == Expected[ActionIndex]));
				ASSERT_THAT(AreEqual(Action->Bindings.Num(), Action->BindingLevels.Num()));
			}

			// The level matches BindingMenu::FindParameterLevel.
			const FProperty* ReleaseTime = FSubsonicEventAction_GeneratorSourceStop::StaticStruct()->FindPropertyByName(ReleaseTimeName);
			ASSERT_THAT(IsNotNull(ReleaseTime));
			ASSERT_THAT(IsTrue(BindingMenu::FindParameterLevel(Collection->GetDefinition(), PlayEventName, "Fade", ReleaseTime) == BindingMenu::EParameterLevel::Event));

			// An unbound property reports no level. The edit drops the binding no parameter drives.
			TestRunner->AddExpectedMessagePlain(TEXT("Subsonic: removed the binding from property"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Subsystem->UnbindActionProperty(Collection, PlayEventName, 0, ReleaseTimeName);
			const FSubsonicEventCollectionDescription UnboundDescription = Subsystem->DescribeEventCollection(Collection);
			const FSubsonicActionDescription* Unbound = FindAction(UnboundDescription, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(Unbound));
			ASSERT_THAT(IsTrue(Unbound->BindingLevels.IsEmpty()));
		}

		TEST_METHOD(InspectorBindOfTheWholeSoundsDropsTheBindingsInsideAtOnce)
		{
			using namespace EventCollectionEditorSubsystemBindingsTestPrivate;

			USubsonicEventCollection* Scripted = MakePlaySourceCollection(*Subsystem);
			USubsonicEventCollection* Picked = MakePlaySourceCollection(*Subsystem);
			for (USubsonicEventCollection* Collection : { Scripted, Picked })
			{
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, VolumePath, GainName);
				Subsystem->BindActionProperty(Collection, PlayEventName, 0, SharedVolumePath, GainName);
			}

			const TArray<FSubsonicRemovedBinding> Replaced = Subsystem->BindActionProperty(Scripted, PlayEventName, 0, SoundsPath, SoundsName);
			ASSERT_THAT(AreEqual(2, Replaced.Num()));

			// The pick the Inspector's binding menu makes on the Sounds row (see FSubsonicPropertyBindingExtension::AddParamBinding).
			TransactEventCollection(INVTEXT("Add Subsonic Parameter Binding"), *Picked, [Picked](Core::FSubsonicEventCollectionDefinition& Definition)
			{
				const Core::FActionHandle ActionHandle { .Event = { .Collection = Picked->GetHandle(), .EventName = PlayEventName }, .Index = 0 };
				Core::FSubsonicEventActionDefinition* ActionDefinition = Definition.FindMutableAction(ActionHandle);
				Core::FSubsonicEventActionBase* ActionBase = ActionDefinition ? ActionDefinition->GetMutableActionBase() : nullptr;
				const UScriptStruct* ActionStruct = ActionDefinition ? ActionDefinition->GetAction().GetScriptStruct() : nullptr;
				if (ActionBase && ActionStruct)
				{
					EventCollectionEdits::BindPickedProperty(Definition, PlayEventName, *ActionBase, *ActionStruct, SoundsName, SoundsPath);
				}
			});

			const FSubsonicEventCollectionDescription ScriptedActionDescription = Subsystem->DescribeEventCollection(Scripted);
			const FSubsonicActionDescription* ScriptedAction = FindAction(ScriptedActionDescription, PlayEventName, 0);
			const FSubsonicEventCollectionDescription PickedActionDescription = Subsystem->DescribeEventCollection(Picked);
			const FSubsonicActionDescription* PickedAction = FindAction(PickedActionDescription, PlayEventName, 0);
			ASSERT_THAT(IsNotNull(ScriptedAction));
			ASSERT_THAT(IsNotNull(PickedAction));
			ASSERT_THAT(IsTrue(PickedAction->Bindings.OrderIndependentCompareEqual(ScriptedAction->Bindings)));
			ASSERT_THAT(AreEqual(1, PickedAction->Bindings.Num()));
			ASSERT_THAT(AreEqual(SoundsName, PickedAction->Bindings.FindRef(SoundsPath)));
			ASSERT_THAT(IsNull(PickedAction->Bindings.Find(VolumePath)));
			ASSERT_THAT(IsNull(PickedAction->Bindings.Find(SharedVolumePath)));

			// One undo restores both inner bindings.
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Picked, PlayEventName, 0, VolumePath)));
			ASSERT_THAT(AreEqual(GainName, GetBinding(*Subsystem, Picked, PlayEventName, 0, SharedVolumePath)));
		}
	};
} // namespace UE::Subsonic::Editor::Test
