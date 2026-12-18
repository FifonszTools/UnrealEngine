// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelEvent.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

constexpr const TCHAR* Snippet = TEXT(R"(
	esm_module<public> := module:
	    esm_limit<public>:int = 5
	    esm_label<public>:string = "a"
	    esm_holder<public> := class:
	        Count<public>:int = 1
)");

static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse edit scope module test")));
}

/** Counts OnModelEdited per path for as long as it lives. */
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

static UE::Core::FVersePath ModulePath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("esm_module"));
}

static UE::Core::FVersePath HolderPath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("esm_module/esm_holder"));
}

static TSharedRef<FVerseCodeModelTransactionContext> MakeTransactions(const FVerseCodeModelTestScope& Scope)
{
	return FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
}

static FVerseCodeModelIntValue* FindLimit(FVerseEditScope& Edit)
{
	FVerseCodeModelVerseModule* Module = Edit.GetMutableModule(ModulePath());
	return Module != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Module->GetMutableField(TEXT("esm_limit"))).Get() : nullptr;
}

static int64 ReadLimit(const FVerseCodeModel& CodeModel)
{
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath()).Pin();
	const TSharedPtr<const FVerseCodeModelField> Field = Module.IsValid() ? Module->GetField(TEXT("esm_limit")).Pin() : nullptr;
	const FVerseCodeModelIntValue* Limit = Field.IsValid() ? CastNode<FVerseCodeModelIntValue>(Field->GetValue().Pin().Get()) : nullptr;
	return Limit != nullptr ? Limit->GetValue() : INDEX_NONE;
}

static int64 ReadHolderCount(const FVerseCodeModel& CodeModel)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(HolderPath()).Pin();
	const TSharedPtr<const FVerseCodeModelField> Field = Class.IsValid() ? Class->GetField(TEXT("Count")).Pin() : nullptr;
	const FVerseCodeModelIntValue* Count = Field.IsValid() ? CastNode<FVerseCodeModelIntValue>(Field->GetValue().Pin().Get()) : nullptr;
	return Count != nullptr ? Count->GetValue() : INDEX_NONE;
}

static bool HasModuleField(const FVerseCodeModel& CodeModel, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath()).Pin();
	return Module.IsValid() && Module->GetField(FieldName).IsValid();
}

} // namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests

// -----------------------------------------------------------------------------------------------------
// A scope opened on a module captures the module's own members: the edit is announced once through
// OnModelEdited as the action closes, is one undo entry, and undo and redo each announce it again.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleNotificationAndUndoTest, "System.VerseCodeModel.EditScope.Module.OneNotificationAndUndo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleNotificationAndUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());
	{
		FVerseEditScope Edit(Transactions, ModulePath(), FText::FromString(TEXT("Edit the module")));
		FVerseCodeModelIntValue* Limit = FindLimit(Edit);
		if (!TestNotNull(TEXT("esm_limit"), Limit))
		{
			return false;
		}
		Limit->SetValue(6);
		Limit->SetValue(7);
		TestEqual(TEXT("Nothing is announced while the action is open"), Counter.Total(), 0);
	}

	TestEqual(TEXT("The module is announced once"), Counter.Get(ModulePath()), 1);
	TestEqual(TEXT("No class is announced for a module edit"), Counter.Total(), 1);
	TestEqual(TEXT("The edit is in the model"), ReadLimit(Scope.GetCodeModel()), int64(7));

	TestTrue(TEXT("One undo entry for the action"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the member back"), ReadLimit(Scope.GetCodeModel()), int64(5));
	TestEqual(TEXT("Undo announces the module"), Counter.Get(ModulePath()), 2);
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo makes the edit again"), ReadLimit(Scope.GetCodeModel()), int64(7));
	TestEqual(TEXT("Redo announces the module"), Counter.Get(ModulePath()), 3);

	// A scope that changes nothing announces nothing and records nothing.
	const int32 Before = Counter.Total();
	ResetUndoBuffer();
	{
		FVerseEditScope Edit(Transactions, ModulePath(), FText::FromString(TEXT("No change")));
		Edit.GetMutableModule(ModulePath());
	}
	TestEqual(TEXT("An unchanged module is not announced"), Counter.Total(), Before);

	ResetUndoBuffer();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A refused action puts the module's members back, a member the action added included, and announces nothing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleFailRollsBackTest, "System.VerseCodeModel.EditScope.Module.FailRollsBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleFailRollsBackTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());
	{
		FVerseEditScope Edit(Transactions, ModulePath(), FText::FromString(TEXT("Refused")));
		FVerseCodeModelVerseModule* Module = Edit.GetMutableModule(ModulePath());
		FVerseCodeModelIntValue* Limit = FindLimit(Edit);
		if (!TestNotNull(TEXT("The module"), Module) || !TestNotNull(TEXT("esm_limit"), Limit))
		{
			return false;
		}
		Limit->SetValue(9);
		TestTrue(TEXT("A member is added"), Module->AddField(TEXT("esm_added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(4)).IsValid());
		TestTrue(TEXT("A member is removed"), Module->RemoveField(TEXT("esm_label")).bOk);
		Edit.Fail(FText::FromString(TEXT("Refused by the test")));
	}

	TestEqual(TEXT("The value is put back"), ReadLimit(Scope.GetCodeModel()), int64(5));
	TestFalse(TEXT("The added member is gone"), HasModuleField(Scope.GetCodeModel(), TEXT("esm_added")));
	TestTrue(TEXT("The removed member is back"), HasModuleField(Scope.GetCodeModel(), TEXT("esm_label")));
	TestEqual(TEXT("A refused action announces nothing"), Counter.Total(), 0);
	TestFalse(TEXT("And records nothing"), GEditor->Trans->CanUndo());

	const TSharedPtr<const FVerseCodeModelVerseModule> Module = Scope.GetCodeModel().FindModule(ModulePath()).Pin();
	TestTrue(TEXT("The module has nothing left to save"), Module.IsValid() && !Module->IsModified());

	ResetUndoBuffer();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An action opened on a class that reaches a module is one undo entry for both, each announced once by its own event.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleWithClassTest, "System.VerseCodeModel.EditScope.Module.OneActionWithAClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleWithClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	FEditedCounter Counter(Scope.GetMutableCodeModel());
	{
		FVerseEditScope Edit(Transactions, HolderPath(), FText::FromString(TEXT("Edit both")));
		FVerseCodeModelClass* Holder = Edit.GetMutableClass(HolderPath());
		FVerseCodeModelIntValue* Count = Holder != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Count"))).Get() : nullptr;
		FVerseCodeModelIntValue* Limit = FindLimit(Edit);
		if (!TestNotNull(TEXT("Count"), Count) || !TestNotNull(TEXT("esm_limit"), Limit))
		{
			return false;
		}
		Count->SetValue(2);
		Limit->SetValue(8);
	}

	TestEqual(TEXT("The class is announced once"), Counter.Get(HolderPath()), 1);
	TestEqual(TEXT("The module is announced once"), Counter.Get(ModulePath()), 1);
	TestEqual(TEXT("And nothing else is"), Counter.Total(), 2);

	TestTrue(TEXT("One undo entry for the action"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the class back"), ReadHolderCount(Scope.GetCodeModel()), int64(1));
	TestEqual(TEXT("Undo puts the module back"), ReadLimit(Scope.GetCodeModel()), int64(5));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Scopes open at the same time are one action for a module as they are for a class: one announcement per path when
// the last of them closes, one undo entry, and one snapshot of a module two of them reach.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleNestedScopesTest, "System.VerseCodeModel.EditScope.Module.NestedScopesAreOneAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleNestedScopesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);

	{
		FEditedCounter Counter(CodeModel);
		{
			FVerseEditScope Outer(Transactions, HolderPath(), FText::FromString(TEXT("Outer on the class")));
			FVerseCodeModelClass* Holder = Outer.GetMutableClass(HolderPath());
			FVerseCodeModelIntValue* Count = Holder != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Count"))).Get() : nullptr;
			if (!TestNotNull(TEXT("Count"), Count))
			{
				return false;
			}
			Count->SetValue(2);
			{
				FVerseEditScope Inner(Transactions, ModulePath(), FText::FromString(TEXT("Inner on the module")));
				FVerseCodeModelIntValue* Limit = FindLimit(Inner);
				if (!TestNotNull(TEXT("esm_limit"), Limit))
				{
					return false;
				}
				Limit->SetValue(8);
			}
			TestEqual(TEXT("Nothing is announced while the action is open, the inner scope's close included"), Counter.Total(), 0);
		}
		TestEqual(TEXT("The class is announced once"), Counter.Get(HolderPath()), 1);
		TestEqual(TEXT("The module is announced once"), Counter.Get(ModulePath()), 1);
		TestEqual(TEXT("And nothing else is"), Counter.Total(), 2);

		TestTrue(TEXT("One undo entry for the action"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo puts the class back"), ReadHolderCount(CodeModel), int64(1));
		TestEqual(TEXT("Undo puts the module back"), ReadLimit(CodeModel), int64(5));
		TestEqual(TEXT("Undo announces the class"), Counter.Get(HolderPath()), 2);
		TestEqual(TEXT("Undo announces the module"), Counter.Get(ModulePath()), 2);
		TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

		TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo edits the class again"), ReadHolderCount(CodeModel), int64(2));
		TestEqual(TEXT("Redo edits the module again"), ReadLimit(CodeModel), int64(8));
		TestEqual(TEXT("Redo announces the class"), Counter.Get(HolderPath()), 3);
		TestEqual(TEXT("Redo announces the module"), Counter.Get(ModulePath()), 3);
		TestEqual(TEXT("And nothing else was announced"), Counter.Total(), 6);
	}

	ResetUndoBuffer();
	{
		FEditedCounter Counter(CodeModel);

		// The enclosing scope goes first, as it can when scopes are held by pointer: the action ends with the last one.
		TUniquePtr<FVerseEditScope> Outer = MakeUnique<FVerseEditScope>(Transactions, HolderPath(), FText::FromString(TEXT("Outer on the class")));
		TUniquePtr<FVerseEditScope> Inner = MakeUnique<FVerseEditScope>(Transactions, ModulePath(), FText::FromString(TEXT("Inner on the module")));
		FVerseCodeModelClass* Holder = Outer->GetMutableClass(HolderPath());
		FVerseCodeModelIntValue* Count = Holder != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Count"))).Get() : nullptr;
		FVerseCodeModelIntValue* Limit = FindLimit(*Inner);
		if (!TestNotNull(TEXT("Count"), Count) || !TestNotNull(TEXT("esm_limit"), Limit))
		{
			return false;
		}
		Count->SetValue(3);
		Limit->SetValue(9);
		Outer.Reset();
		TestEqual(TEXT("Nothing is announced while a scope of the action is open"), Counter.Total(), 0);
		Inner.Reset();

		TestEqual(TEXT("Closed out of order, the class is announced once"), Counter.Get(HolderPath()), 1);
		TestEqual(TEXT("And the module once"), Counter.Get(ModulePath()), 1);
		TestEqual(TEXT("And nothing else is"), Counter.Total(), 2);
		TestTrue(TEXT("One undo entry"), GEditor->UndoTransaction());
		TestEqual(TEXT("The class is back"), ReadHolderCount(CodeModel), int64(2));
		TestEqual(TEXT("The module is back"), ReadLimit(CodeModel), int64(8));
		TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());
	}

	ResetUndoBuffer();
	{
		FEditedCounter Counter(CodeModel);
		{
			FVerseEditScope Outer(Transactions, ModulePath(), FText::FromString(TEXT("Outer on the module")));
			FVerseCodeModelIntValue* OuterLimit = FindLimit(Outer);
			if (!TestNotNull(TEXT("esm_limit, by the outer scope"), OuterLimit))
			{
				return false;
			}
			OuterLimit->SetValue(6);
			{
				FVerseEditScope Inner(Transactions, ModulePath(), FText::FromString(TEXT("Inner on the same module")));
				FVerseCodeModelIntValue* InnerLimit = FindLimit(Inner);
				if (!TestNotNull(TEXT("esm_limit, by the inner scope"), InnerLimit))
				{
					return false;
				}
				InnerLimit->SetValue(7);
			}
			TestEqual(TEXT("Nothing is announced while the action is open"), Counter.Total(), 0);
		}
		TestEqual(TEXT("A module two scopes of the action edited is announced once"), Counter.Get(ModulePath()), 1);
		TestEqual(TEXT("And nothing else is"), Counter.Total(), 1);
		TestEqual(TEXT("The inner scope's edit is in the model"), ReadLimit(CodeModel), int64(7));

		TestTrue(TEXT("One undo entry"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo goes back to the value before the outer scope"), ReadLimit(CodeModel), int64(8));
		TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());
		TestTrue(TEXT("Redo"), GEditor->RedoTransaction());
		TestEqual(TEXT("Redo goes to the inner scope's value"), ReadLimit(CodeModel), int64(7));
		TestEqual(TEXT("Undo and redo each announced the module once"), Counter.Get(ModulePath()), 3);
	}

	ResetUndoBuffer();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module's path raised while OnModelEdited is held is kept as a class's is: the release hands it back once, and
// the scope that closes the action announces it once, whether or not the action changed the module itself.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleRaisedWhileHeldTest, "System.VerseCodeModel.EditScope.Module.RaisedWhileHeld", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleRaisedWhileHeldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);

	{
		FEditedCounter Counter(CodeModel);
		CodeModel.Event().HoldModelEdited();
		CodeModel.Event().NotifyModelEdited(ModulePath());
		CodeModel.Event().NotifyModelEdited(ModulePath());
		TestEqual(TEXT("Nothing is announced while held"), Counter.Total(), 0);

		const TArray<UE::Core::FVersePath> Released = CodeModel.Event().ReleaseModelEdited();
		TestEqual(TEXT("The release hands back one path"), Released.Num(), 1);
		TestTrue(TEXT("Which is the module's"), Released.Contains(ModulePath()));
		TestEqual(TEXT("The release announces nothing itself"), Counter.Total(), 0);

		CodeModel.Event().NotifyModelEdited(ModulePath());
		TestEqual(TEXT("Once released, the module is announced at once"), Counter.Get(ModulePath()), 1);
	}

	{
		FEditedCounter Counter(CodeModel);
		{
			FVerseEditScope Edit(Transactions, ModulePath(), FText::FromString(TEXT("Edit and raise the module")));
			FVerseCodeModelIntValue* Limit = FindLimit(Edit);
			if (!TestNotNull(TEXT("esm_limit"), Limit))
			{
				return false;
			}
			Limit->SetValue(6);
			CodeModel.Event().NotifyModelEdited(ModulePath());
			TestEqual(TEXT("Nothing is announced while the action is open"), Counter.Total(), 0);
		}
		TestEqual(TEXT("A module the action changed, raised as well, is announced once"), Counter.Get(ModulePath()), 1);
		TestEqual(TEXT("And nothing else is"), Counter.Total(), 1);
	}

	{
		FEditedCounter Counter(CodeModel);
		{
			FVerseEditScope Edit(Transactions, HolderPath(), FText::FromString(TEXT("Edit the class, raise the module")));
			FVerseCodeModelClass* Holder = Edit.GetMutableClass(HolderPath());
			FVerseCodeModelIntValue* Count = Holder != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Count"))).Get() : nullptr;
			if (!TestNotNull(TEXT("Count"), Count))
			{
				return false;
			}
			Count->SetValue(2);
			CodeModel.Event().NotifyModelEdited(ModulePath());
			TestEqual(TEXT("Nothing is announced while the action is open"), Counter.Total(), 0);
		}
		TestEqual(TEXT("The class is announced once"), Counter.Get(HolderPath()), 1);
		TestEqual(TEXT("A module the action did not reach, raised while it was open, is announced once"), Counter.Get(ModulePath()), 1);
		TestEqual(TEXT("And nothing else is"), Counter.Total(), 2);
	}

	ResetUndoBuffer();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Undo and redo made while OnModelEdited is held announce nothing: the class and the module they put back are handed
// to whoever releases the hold. With no hold they announce each at once.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseEditScopeModuleUndoWhileHeldTest, "System.VerseCodeModel.EditScope.Module.UndoWhileHeld", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseEditScopeModuleUndoWhileHeldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::EditScopeModuleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	{
		FVerseEditScope Edit(Transactions, HolderPath(), FText::FromString(TEXT("Edit both")));
		FVerseCodeModelClass* Holder = Edit.GetMutableClass(HolderPath());
		FVerseCodeModelIntValue* Count = Holder != nullptr ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Holder->GetMutableField(TEXT("Count"))).Get() : nullptr;
		FVerseCodeModelIntValue* Limit = FindLimit(Edit);
		if (!TestNotNull(TEXT("Count"), Count) || !TestNotNull(TEXT("esm_limit"), Limit))
		{
			return false;
		}
		Count->SetValue(2);
		Limit->SetValue(8);
	}

	FEditedCounter Counter(CodeModel);

	CodeModel.Event().HoldModelEdited();
	TestTrue(TEXT("Undo while held"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo puts the class back"), ReadHolderCount(CodeModel), int64(1));
	TestEqual(TEXT("Undo puts the module back"), ReadLimit(CodeModel), int64(5));
	TestEqual(TEXT("Undo announces nothing while held"), Counter.Total(), 0);
	const TArray<UE::Core::FVersePath> Undone = CodeModel.Event().ReleaseModelEdited();
	TestTrue(TEXT("The release hands back the class undo put back"), Undone.Contains(HolderPath()));
	TestTrue(TEXT("And the module"), Undone.Contains(ModulePath()));
	TestEqual(TEXT("And nothing else"), Undone.Num(), 2);
	TestEqual(TEXT("The release announces nothing itself"), Counter.Total(), 0);

	CodeModel.Event().HoldModelEdited();
	TestTrue(TEXT("Redo while held"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo edits the class again"), ReadHolderCount(CodeModel), int64(2));
	TestEqual(TEXT("Redo edits the module again"), ReadLimit(CodeModel), int64(8));
	TestEqual(TEXT("Redo announces nothing while held"), Counter.Total(), 0);
	const TArray<UE::Core::FVersePath> Redone = CodeModel.Event().ReleaseModelEdited();
	TestTrue(TEXT("The release hands back the class redo edited"), Redone.Contains(HolderPath()));
	TestTrue(TEXT("And the module"), Redone.Contains(ModulePath()));
	TestEqual(TEXT("And nothing else"), Redone.Num(), 2);

	TestTrue(TEXT("Undo with no hold"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo announces the class at once"), Counter.Get(HolderPath()), 1);
	TestEqual(TEXT("And the module"), Counter.Get(ModulePath()), 1);
	TestEqual(TEXT("And nothing else"), Counter.Total(), 2);

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
