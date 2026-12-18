// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

namespace UE::VerseCodeModel::Transactions::EditScopeTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

constexpr const TCHAR* Snippet = TEXT(R"(
	scope_first<public> := class:
	    Count<public>:int = 1
	    Word<public>:string = "a"

	scope_second<public> := class:
	    Count<public>:int = 1
)");

static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse edit scope test")));
}

/** Counts OnModelEdited per class for as long as it lives. */
struct FEditedCounter
{
	explicit FEditedCounter(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
		Handle = CodeModel.Event().OnModelEdited().AddLambda([this](const UE::Core::FVersePath& VersePath) { ++Counts.FindOrAdd(VersePath.ToString()); });
	}

	~FEditedCounter()
	{
		CodeModel.Event().OnModelEdited().Remove(Handle);
	}

	int32 Get(const UE::Core::FVersePath& VersePath) const
	{
		const int32* Count = Counts.Find(VersePath.ToString());
		return Count != nullptr ? *Count : 0;
	}

	int32 Total() const
	{
		int32 Sum = 0;
		for (const TPair<FString, int32>& Pair : Counts)
		{
			Sum += Pair.Value;
		}
		return Sum;
	}

	FVerseCodeModel& CodeModel;

	FDelegateHandle Handle;

	TMap<FString, int32> Counts;
};

static UE::Core::FVersePath FirstPath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("scope_first"));
}

static UE::Core::FVersePath SecondPath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("scope_second"));
}

static TSharedRef<FVerseCodeModelTransactionContext> MakeTransactions(const FVerseCodeModelTestScope& Scope)
{
	return FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
}

static FVerseCodeModelIntValue* FindCount(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath)
{
	FVerseCodeModelClass* Class = Edit.GetMutableClass(ClassVersePath);
	return Class != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count"))).Get() : nullptr;
}

static int64 ReadCount(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	const TSharedPtr<const FVerseCodeModelField> Field = Class.IsValid() ? Class->GetField(TEXT("Count")).Pin() : nullptr;
	const FVerseCodeModelIntValue* Count = Field.IsValid() ? CastNode<FVerseCodeModelIntValue>(Field->GetValue().Pin().Get()) : nullptr;
	return Count != nullptr ? Count->GetValue() : INDEX_NONE;
}

} // namespace UE::VerseCodeModel::Transactions::EditScopeTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeSingleNotificationTest, "System.VerseCodeModel.EditScope.OneNotificationPerClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeSingleNotificationTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Edit both")));
		FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath());
		if (!TestNotNull(TEXT("First Count"), FirstCount))
		{
			return false;
		}
		FirstCount->SetValue(2);
		FirstCount->SetValue(3);
		{
			FVerseEditScope Inner(Transactions, SecondPath(), FText::FromString(TEXT("Inner")));
			if (FVerseCodeModelIntValue* SecondCount = FindCount(Inner, SecondPath()))
			{
				SecondCount->SetValue(4);
			}
		}
		TestEqual(TEXT("Nothing is announced while the action is open, the inner scope's close included"), Counter.Total(), 0);
	}

	TestEqual(TEXT("The first class is announced once"), Counter.Get(FirstPath()), 1);
	TestEqual(TEXT("The second class is announced once"), Counter.Get(SecondPath()), 1);
	TestTrue(TEXT("One undo entry for the action"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the first class back"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));
	TestEqual(TEXT("Undo puts the second class back"), ReadCount(Scope.GetCodeModel(), SecondPath()), int64(1));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	// A scope that changes nothing announces nothing.
	const int32 Before = Counter.Total();
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("No change")));
		Edit.GetMutableClass(FirstPath());
	}
	TestEqual(TEXT("An unchanged class is not announced"), Counter.Total(), Before);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeFailRollsBackTest, "System.VerseCodeModel.EditScope.FailRollsBackEveryClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeFailRollsBackTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("scope_added"));
	FString FirstSourceAtStart;
	TestTrue(TEXT("The first class is held"), CodeModel.FindClass(FirstPath()).IsValid());
	TestTrue(TEXT("Regenerates the first class"), CodeModel.Source().RegenerateClassSourceText(FirstPath(), FirstSourceAtStart));

	FEditedCounter Counter(CodeModel);
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Refused action")));
		FVerseCodeModelClass* First = Edit.GetMutableClass(FirstPath());
		if (!TestNotNull(TEXT("First class"), First))
		{
			return false;
		}
		TestTrue(TEXT("Adds a field"), First->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(7))).IsValid());
		if (FVerseCodeModelIntValue* SecondCount = FindCount(Edit, SecondPath()))
		{
			SecondCount->SetValue(9);
		}
		Edit.Touch(AddedPath);
		TestTrue(TEXT("Adds a class"), CodeModel.AddClass(AddedPath).IsValid());

		// A later part is refused: the reason the model answers becomes the action's.
		TestFalse(TEXT("A second Extra is refused"), Edit.Check(First->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(8)))));
		TestTrue(TEXT("The scope has failed"), Edit.HasFailed());
		TestTrue(TEXT("The reason is the model's"), Edit.GetRefusal().ToString().Contains(TEXT("already declares 'Extra'")));
		AddInfo(FString::Printf(TEXT("Refusal: %s"), *Edit.GetRefusal().ToString()));

		Edit.Fail(FText::FromString(TEXT("A second reason")));
		TestFalse(TEXT("The first reason is kept"), Edit.GetRefusal().ToString() == TEXT("A second reason"));
	}

	FString FirstSourceAfter;
	CodeModel.Source().RegenerateClassSourceText(FirstPath(), FirstSourceAfter);
	TestEqual(TEXT("The first class reads as at the start"), FirstSourceAfter, FirstSourceAtStart);
	TestEqual(TEXT("The second class is put back"), ReadCount(CodeModel, SecondPath()), int64(1));
	TestFalse(TEXT("The added class is taken out"), CodeModel.FindClass(AddedPath).IsValid());
	TestFalse(TEXT("A failed action records nothing"), GEditor->Trans->CanUndo());
	TestEqual(TEXT("A failed action announces nothing"), Counter.Total(), 0);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeNestedFailTest, "System.VerseCodeModel.EditScope.InnerFailFailsTheAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeNestedFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Outer")));
		if (FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath()))
		{
			FirstCount->SetValue(5);
		}
		{
			FVerseEditScope Inner(Transactions, SecondPath(), FText::FromString(TEXT("Inner")));
			if (FVerseCodeModelIntValue* SecondCount = FindCount(Inner, SecondPath()))
			{
				SecondCount->SetValue(6);
			}
			Inner.Fail(FText::FromString(TEXT("Inner refused")));
		}
		TestTrue(TEXT("The inner refusal reaches the outer scope"), Edit.HasFailed());
		TestEqual(TEXT("With its reason"), Edit.GetRefusal().ToString(), FString(TEXT("Inner refused")));
	}

	TestEqual(TEXT("The outer scope's class is put back"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));
	TestEqual(TEXT("The inner scope's class is put back"), ReadCount(Scope.GetCodeModel(), SecondPath()), int64(1));
	TestFalse(TEXT("Nothing is recorded"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeContainedFailTest, "System.VerseCodeModel.EditScope.ContainedInnerFailKeepsTheAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeContainedFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Script")));
		Edit.ContainNestedFailures();
		{
			FVerseEditScope Step = FVerseEditScope::JoinOpenTransaction(Transactions, FirstPath());
			if (FVerseCodeModelIntValue* FirstCount = FindCount(Step, FirstPath()))
			{
				FirstCount->SetValue(5);
			}
		}
		{
			// A refused step, on a class the action already changed and on one it had not reached.
			FVerseEditScope Step = FVerseEditScope::JoinOpenTransaction(Transactions, SecondPath());
			if (FVerseCodeModelIntValue* FirstCount = FindCount(Step, FirstPath()))
			{
				FirstCount->SetValue(9);
			}
			if (FVerseCodeModelIntValue* SecondCount = FindCount(Step, SecondPath()))
			{
				SecondCount->SetValue(6);
			}
			Step.Fail(FText::FromString(TEXT("Step refused")));
		}
		TestFalse(TEXT("The refused step does not fail the action"), Edit.HasFailed());
		TestEqual(TEXT("The refused step's edit of the changed class is put back to the action's"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(5));
		TestEqual(TEXT("And of the class it reached first"), ReadCount(Scope.GetCodeModel(), SecondPath()), int64(1));
	}

	TestEqual(TEXT("The first step stands"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(5));
	TestTrue(TEXT("One action is recorded"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the first class back"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Script")));
		Edit.ContainNestedFailures();
		if (FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath()))
		{
			FirstCount->SetValue(7);
		}
		Edit.Fail(FText::FromString(TEXT("The script raised")));
	}
	TestEqual(TEXT("The action's own failure still puts everything back"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeJoinWithoutTransactionTest, "System.VerseCodeModel.EditScope.JoinWithoutTransactionAnnounces", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeJoinWithoutTransactionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());
	{
		FVerseEditScope Edit = FVerseEditScope::JoinOpenTransaction(Transactions, FirstPath());
		if (FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath()))
		{
			FirstCount->SetValue(8);
		}
	}

	TestEqual(TEXT("Announced once with no transaction open"), Counter.Get(FirstPath()), 1);
	TestFalse(TEXT("Recorded nothing with no transaction open"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeOutOfOrderTest, "System.VerseCodeModel.EditScope.OutOfOrderCloseIsOneAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeOutOfOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());

	// The enclosing scope goes first, as it can when scopes are held by pointer: the action ends with the last one.
	TUniquePtr<FVerseEditScope> Outer = MakeUnique<FVerseEditScope>(Transactions, FirstPath(), FText::FromString(TEXT("Outer")));
	TUniquePtr<FVerseEditScope> Inner = MakeUnique<FVerseEditScope>(Transactions, SecondPath(), FText::FromString(TEXT("Inner")));
	if (FVerseCodeModelIntValue* FirstCount = FindCount(*Outer, FirstPath()))
	{
		FirstCount->SetValue(2);
	}
	if (FVerseCodeModelIntValue* SecondCount = FindCount(*Inner, SecondPath()))
	{
		SecondCount->SetValue(3);
	}
	Outer.Reset();
	TestEqual(TEXT("Nothing is announced while a scope of the action is open"), Counter.Total(), 0);
	Inner.Reset();

	TestEqual(TEXT("The first class is announced once"), Counter.Get(FirstPath()), 1);
	TestEqual(TEXT("The second class is announced once"), Counter.Get(SecondPath()), 1);
	TestTrue(TEXT("One undo entry"), GEditor->UndoTransaction());
	TestEqual(TEXT("The first class is back"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));
	TestEqual(TEXT("The second class is back"), ReadCount(Scope.GetCodeModel(), SecondPath()), int64(1));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	// A scope that only joined, with no transaction open, keeps the transaction a scope inside it opened.
	{
		FVerseEditScope Join = FVerseEditScope::JoinOpenTransaction(Transactions, FirstPath());
		{
			FVerseEditScope Write(Transactions, FirstPath(), FText::FromString(TEXT("Write")));
			if (FVerseCodeModelIntValue* FirstCount = FindCount(Write, FirstPath()))
			{
				FirstCount->SetValue(4);
			}
		}
	}
	TestTrue(TEXT("The nested write is undoable"), GEditor->UndoTransaction());
	TestEqual(TEXT("The first class is back after it"), ReadCount(Scope.GetCodeModel(), FirstPath()), int64(1));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeContainedRenameFailTest, "System.VerseCodeModel.EditScope.ContainedRenameFailLeavesNoTrace", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeContainedRenameFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const UE::Core::FVersePath RenamedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("scope_second_renamed"));
	TestTrue(TEXT("The second class is held"), CodeModel.FindClass(SecondPath()).IsValid());

	FEditedCounter Counter(CodeModel);
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Script")));
		Edit.ContainNestedFailures();
		if (FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath()))
		{
			FirstCount->SetValue(5);
		}
		{
			// A refused step that renamed a class the action had not reached.
			FVerseEditScope Step = FVerseEditScope::JoinOpenTransaction(Transactions, SecondPath());
			TestEqual(TEXT("The step renames the second class"), CodeModel.RenameClass(SecondPath(), TEXT("scope_second_renamed")), RenamedPath);
			Step.Fail(FText::FromString(TEXT("Step refused")));
		}
		TestFalse(TEXT("The refused step does not fail the action"), Edit.HasFailed());
		TestTrue(TEXT("The refused rename is put back"), CodeModel.FindClass(SecondPath()).IsValid() && !CodeModel.FindClass(RenamedPath).IsValid());
	}

	TestEqual(TEXT("The first class is announced once"), Counter.Get(FirstPath()), 1);
	TestEqual(TEXT("The class the refused step renamed is not announced"), Counter.Get(SecondPath()), 0);
	TestEqual(TEXT("Nor is the name it was refused"), Counter.Get(RenamedPath), 0);

	TestTrue(TEXT("One action is recorded"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the first class back"), ReadCount(CodeModel, FirstPath()), int64(1));
	TestTrue(TEXT("Undo leaves the second class at its path"), CodeModel.FindClass(SecondPath()).IsValid());
	TestFalse(TEXT("Undo does not apply the refused rename"), CodeModel.FindClass(RenamedPath).IsValid());
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeContainedRemoveFailTest, "System.VerseCodeModel.EditScope.ContainedRemoveFailLeavesNoTrace", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeContainedRemoveFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);

	// Added to a file of its own before the action: RemoveClass forgets such a class outright, so putting it back adds it anew.
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("scope_added_before"));
	if (!TestTrue(TEXT("Adds a class before the action"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	FEditedCounter Counter(CodeModel);
	{
		FVerseEditScope Edit(Transactions, FirstPath(), FText::FromString(TEXT("Script")));
		Edit.ContainNestedFailures();
		if (FVerseCodeModelIntValue* FirstCount = FindCount(Edit, FirstPath()))
		{
			FirstCount->SetValue(5);
		}
		{
			// A refused step that removed a class the action had not reached.
			FVerseEditScope Step = FVerseEditScope::JoinOpenTransaction(Transactions, AddedPath);
			TestTrue(TEXT("The step removes the added class"), CodeModel.RemoveClass(AddedPath).bOk);
			Step.Fail(FText::FromString(TEXT("Step refused")));
		}
		TestFalse(TEXT("The refused step does not fail the action"), Edit.HasFailed());
		TestTrue(TEXT("The refused removal is put back"), CodeModel.FindClass(AddedPath).IsValid());
	}

	TestEqual(TEXT("The first class is announced once"), Counter.Get(FirstPath()), 1);
	TestEqual(TEXT("The class the refused step removed is not announced"), Counter.Get(AddedPath), 0);

	TestTrue(TEXT("One action is recorded"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the first class back"), ReadCount(CodeModel, FirstPath()), int64(1));
	TestTrue(TEXT("Undo leaves the class added before the action"), CodeModel.FindClass(AddedPath).IsValid());
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
