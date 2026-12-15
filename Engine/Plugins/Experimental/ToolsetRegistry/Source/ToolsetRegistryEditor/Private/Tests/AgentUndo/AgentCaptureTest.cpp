// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ScriptArray.h"
#include "Misc/AutomationTest.h"
#include "Misc/Change.h"
#include "Templates/UniquePtr.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include "AgentUndo/AgentCaptureTransaction.h"
#include "AsyncFunctionResultEditor/TransactionBufferOverride.h"

#include "AgentUndo/AgentUndoTransBuffer.h"
#include "AgentUndo/AgentUndoRecords.h"
#include "Tests/AgentUndo/AgentUndoTestObjects.h"
#include "Tests/ToolsetRegistryTestFlags.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ToolsetRegistry
{
	// A change held outside the object's properties, as mesh and other editing
	// tools hand to the transaction.
	class FAgentCaptureTestChange final : public FCommandChange
	{
	public:
		virtual void Apply(UObject* Object) override
		{
		}

		virtual void Revert(UObject* Object) override
		{
		}

		virtual FString ToString() const override
		{
			return TEXT("FAgentCaptureTestChange");
		}
	};

	BEGIN_DEFINE_SPEC(
		FAgentCaptureSpec,
		"AIAssistant.ToolsetRegistry.AgentCapture",
		ToolsetRegistryTest::Flags)
		TSharedPtr<FAgentUndoRecordStore> Store;
		TStrongObjectPtr<UAgentUndoTestObject> Object;

		// Owned the way a tool call owns its capture buffer, so the specs
		// exercise the same lifetime production does. The tracker specs also
		// install it: a tracker claims a creation only while its own buffer is
		// the editor's.
		TStrongObjectPtr<UAgentUndoTransBuffer> Buffer;

		void SetInitialState()
		{
			Object->IntValue = 1;
			Object->StringValue = TEXT("original");
			Object->IntArray = {1, 2, 3};
		}

		void MutateState()
		{
			Object->IntValue = 42;
			Object->StringValue = TEXT("mutated");
			Object->IntArray = {9, 8};
		}

		void ExpectInitialState()
		{
			(void)TestEqual(TEXT("IntValue"), Object->IntValue, 1);
			(void)TestEqual(TEXT("StringValue"), Object->StringValue, TEXT("original"));
			(void)TestEqual(TEXT("IntArrayNum"), Object->IntArray.Num(), 3);
		}
	END_DEFINE_SPEC(FAgentCaptureSpec)

	void FAgentCaptureSpec::Define()
	{
		BeforeEach([this]
		{
			Store = MakeShared<FAgentUndoRecordStore>();
			Object.Reset(NewObject<UAgentUndoTestObject>(GetTransientPackage()));
			Object->SetFlags(RF_Transactional);
			SetInitialState();
		});

		AfterEach([this]
		{
			Buffer.Reset();
			Store.Reset();
			Object.Reset();
		});

		Describe(TEXT("FAgentCaptureTransaction"), [this]
		{
			It(TEXT("captures a safe record on SaveObject and keeps base bookkeeping"), [this]
			{
				FAgentCaptureTransaction Transaction(TEXT("AgentCaptureSpec"));
				Transaction.SetRecordStore(Store);

				Transaction.SaveObject(Object.Get());
				MutateState();

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);
				(void)TestTrue(
					TEXT("BaseContainsObject"), Transaction.ContainsObject(Object.Get()));

				(void)Store->RestoreAll();
				ExpectInitialState();
			});

			It(TEXT("captures a full-object record on SaveArray"), [this]
			{
				FAgentCaptureTransaction Transaction(TEXT("AgentCaptureSpec"));
				Transaction.SetRecordStore(Store);

				// Mirrors a TTransArray-style notification. The null struct
				// callbacks would crash the engine's array-delta record; the
				// capture transaction must take the full-object path instead.
				Transaction.SaveArray(
					Object.Get(), reinterpret_cast<FScriptArray*>(&Object->IntArray),
					/*Index=*/0, /*Count=*/1, /*Oper=*/0,
					/*ElementSize=*/sizeof(int32), /*ElementAlignment=*/alignof(int32),
					/*DefaultConstructor=*/nullptr, /*Serializer=*/nullptr,
					/*Destructor=*/nullptr);
				Object->IntArray = {9, 8};

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);
				(void)TestTrue(
					TEXT("BaseContainsObject"), Transaction.ContainsObject(Object.Get()));

				(void)Store->RestoreAll();
				ExpectInitialState();
			});

			It(TEXT("captures each object once across repeated saves"), [this]
			{
				FAgentCaptureTransaction Transaction(TEXT("AgentCaptureSpec"));
				Transaction.SetRecordStore(Store);

				Transaction.SaveObject(Object.Get());
				MutateState();
				Transaction.SaveObject(Object.Get());

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);

				(void)Store->RestoreAll();
				ExpectInitialState();
			});

			It(TEXT("tolerates a missing record store"), [this]
			{
				FAgentCaptureTransaction Transaction(TEXT("AgentCaptureSpec"));
				Transaction.SaveObject(Object.Get());
				(void)TestTrue(
					TEXT("BaseContainsObject"), Transaction.ContainsObject(Object.Get()));
			});

			It(TEXT("keeps a StoreUndo record although the object's properties are unchanged"),
				[this]
			{
				FAgentCaptureTransaction Transaction(TEXT("AgentCaptureSpec"));
				Transaction.SetRecordStore(Store);

				Transaction.StoreUndo(Object.Get(), MakeUnique<FAgentCaptureTestChange>());
				Store->DropUnchangedRecords({});

				TestEqual(TEXT("StoreNum"), Store->Num(), 1);
			});
		});

		Describe(TEXT("UAgentUndoTransBuffer"), [this]
		{
			BeforeEach([this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				Buffer->SetRecordStore(Store);
			});

			It(TEXT("routes Modify() into the record store during a transaction"), [this]
			{
				(void)Buffer->Begin(TEXT("AgentCaptureSpec"), FText::GetEmpty());
				Object->Modify();
				MutateState();
				(void)Buffer->End();

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);

				(void)Store->RestoreAll();
				ExpectInitialState();
			});

			It(TEXT("stops capturing when the store is cleared mid-transaction"), [this]
			{
				// Clearing has to reach the transaction already begun, not just
				// the member later ones copy, so a transaction left open by work
				// still in flight stops teeing into a store nobody owns.
				(void)Buffer->Begin(TEXT("AgentCaptureSpec"), FText::GetEmpty());
				Buffer->SetRecordStore({});
				Object->Modify();
				MutateState();
				(void)Buffer->End();

				TestEqual(TEXT("StoreNum"), Store->Num(), 0);
			});

			It(TEXT("captures through nested begins"), [this]
			{
				(void)Buffer->Begin(TEXT("AgentCaptureSpec"), FText::GetEmpty());
				(void)Buffer->Begin(TEXT("AgentCaptureSpec"), FText::GetEmpty());
				Object->Modify();
				MutateState();
				(void)Buffer->End();
				(void)Buffer->End();

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);
				(void)TestFalse(TEXT("NoActiveTransaction"), Buffer->IsActive());

				(void)Store->RestoreAll();
				ExpectInitialState();
			});

			It(TEXT("refuses undo and redo requests"), [this]
			{
				AddExpectedMessage(
					TEXT("ignoring an undo request made during an agent tool call"),
					ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains,
					/*Occurrences=*/1, /*IsRegex=*/false);
				AddExpectedMessage(
					TEXT("ignoring a redo request made during an agent tool call"),
					ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains,
					/*Occurrences=*/1, /*IsRegex=*/false);

				(void)Buffer->Begin(TEXT("AgentCaptureSpec"), FText::GetEmpty());
				Object->Modify();
				MutateState();
				(void)Buffer->End();

				(void)TestFalse(TEXT("UndoRefused"), Buffer->Undo(/*bCanRedo=*/true));
				(void)TestFalse(TEXT("RedoRefused"), Buffer->Redo());
				// The refused undo must not have flip-applied the engine record.
				(void)TestEqual(TEXT("IntValueUntouched"), Object->IntValue, 42);
			});
		});

		Describe(TEXT("FAgentCreatedObjectTracker"), [this]
		{
			It(TEXT("tracks transactional objects created while active"), [this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				UAgentUndoTestObject* Created =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				Tracker.FlushTo(*Store);

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);

				(void)Store->RestoreAll();
				(void)TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
			});

			It(TEXT("ignores objects without RF_Transactional"), [this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				(void)NewObject<UAgentUndoTestObject>(GetTransientPackage());
				Tracker.FlushTo(*Store);

				(void)TestTrue(TEXT("StoreEmpty"), Store->IsEmpty());
			});

			It(TEXT("ignores transient objects"), [this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				(void)NewObject<UAgentUndoTestObject>(
					GetTransientPackage(), NAME_None, RF_Transactional | RF_Transient);
				Tracker.FlushTo(*Store);

				(void)TestTrue(TEXT("StoreEmpty"), Store->IsEmpty());
			});

			It(TEXT("keeps an object created inside an outer that was transient at the time"),
				[this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				// Spawned the way a level's Scene Graph actor is: transient while it
				// builds what it owns, then made transactional and persistent.
				UAgentUndoTestObject* Outer = NewObject<UAgentUndoTestObject>(
					GetTransientPackage(), NAME_None, RF_Transient);
				UAgentUndoTestObject* Inner = NewObject<UAgentUndoTestObject>(
					Outer, NAME_None, RF_Transactional);
				Outer->SetFlags(RF_Transactional);
				Outer->ClearFlags(RF_Transient);
				Tracker.FlushTo(*Store);

				TestTrue(TEXT("StoreEmpty"), Store->IsEmpty());

				Store->RestoreAll();
				TestTrue(TEXT("InnerAlive"), IsValid(Inner));
				TestTrue(TEXT("InnerStillInOuter"), Inner->GetOuter() == Outer);
			});

			It(TEXT("tracks an object created inside an outer that was not transient"), [this]
			{
				UAgentUndoTestObject* Outer = NewObject<UAgentUndoTestObject>(
					GetTransientPackage(), NAME_None, RF_Transactional);

				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				UAgentUndoTestObject* Inner = NewObject<UAgentUndoTestObject>(
					Outer, NAME_None, RF_Transactional);
				Tracker.FlushTo(*Store);

				TestEqual(TEXT("StoreNum"), Store->Num(), 1);

				Store->RestoreAll();
				TestFalse(TEXT("InnerDestroyed"), IsValid(Inner));
				TestTrue(TEXT("OuterAlive"), IsValid(Outer));
			});

			It(TEXT("ignores objects that died before the flush"), [this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				UAgentUndoTestObject* Created =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				Created->MarkAsGarbage();
				Tracker.FlushTo(*Store);

				(void)TestTrue(TEXT("StoreEmpty"), Store->IsEmpty());
			});

			It(TEXT("transfers tracking from a replaced instance to its replacement"), [this]
			{
				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				UAgentUndoTestObject* Old =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				UAgentUndoTestObject* Replacement =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);

				TMap<UObject*, UObject*> OldToNew;
				OldToNew.Add(Old, Replacement);
				Tracker.HandleObjectsReinstanced(OldToNew);
				Old->MarkAsGarbage();
				Tracker.FlushTo(*Store);

				(void)TestEqual(TEXT("StoreNum"), Store->Num(), 1);

				(void)Store->RestoreAll();
				(void)TestFalse(TEXT("ReplacementDestroyed"), IsValid(Replacement));
			});

			It(TEXT("drops replacements of instances that predate the window"), [this]
			{
				UAgentUndoTestObject* PreExisting =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);

				Buffer.Reset(NewObject<UAgentUndoTransBuffer>());
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Buffer.Get());
				FAgentCreatedObjectTracker Tracker(Buffer.Get());
				UAgentUndoTestObject* Replacement =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);

				TMap<UObject*, UObject*> OldToNew;
				OldToNew.Add(PreExisting, Replacement);
				Tracker.HandleObjectsReinstanced(OldToNew);
				Tracker.FlushTo(*Store);

				(void)TestTrue(TEXT("StoreEmpty"), Store->IsEmpty());
				(void)TestTrue(TEXT("ReplacementAlive"), IsValid(Replacement));
			});
		});
	}
}

#endif
