// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

namespace UE::VerseCodeModel::Transactions::OpaqueInitializerUndoTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

static const TCHAR* const UndoSnippet = TEXT(R"(
	init_undo_limit<public>:float = 3.5

	init_undo_subject<public> := class:
	    Limit<public>:float = init_undo_limit
	    Count<public>:int = Abs(-4)
	    Limits<public>:[]float = array{1.0, init_undo_limit}
	    Other<public>:int = 1
)");

static FString RegenerateSubject(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class)
{
	FString SourceText;
	CodeModel.Source().RegenerateClassSourceText(Class.GetVersePath(), SourceText);
	return SourceText;
}

} // namespace UE::VerseCodeModel::Transactions::OpaqueInitializerUndoTests

/**
 * Undo and redo of edits beside initializers the catalog has no value for: the restored class spells them as the
 * source does.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionOpaqueInitializerTest, "System.VerseCodeModel.Transaction.OpaqueInitializer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionOpaqueInitializerTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::OpaqueInitializerUndoTests;

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(UndoSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("init_undo_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelIntValue> Other = ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Other")));
	const TSharedPtr<FVerseCodeModelArrayValue> Limits = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Limits")));
	if (!TestNotNull(TEXT("Other is an int"), Other.Get()) || !TestNotNull(TEXT("Limits is an array"), Limits.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateSubject(CodeModel, *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Other")));
		Other->SetValue(2);
	}
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Move an element")));
		TestTrue(TEXT("The element is moved"), Limits->MoveElement(1, 0).bOk);
	}
	const FString SourceAfterEdits = RegenerateSubject(CodeModel, *Class);
	AddInfo(FString::Printf(TEXT("After the edits the file regenerates as:\n%s"), *SourceAfterEdits));

	const auto CheckKept = [this](bool bKept, const FString& What)
	{
		TestTrue(*What, bKept);

	};

	const FString Stripped = SourceAfterEdits.Replace(TEXT(" "), TEXT("")).Replace(TEXT("\n"), TEXT("")).Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\t"), TEXT(""));
	CheckKept(Stripped.Contains(TEXT("array{init_undo_limit,1.0}")), TEXT("After the move, the array spells its named constant"));

	TestTrue(TEXT("Undoes the move"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undoes the set"), GEditor->UndoTransaction());
	const FString SourceAfterUndo = RegenerateSubject(CodeModel, *Class);
	AddInfo(FString::Printf(TEXT("After the undo the file regenerates as:\n%s"), *SourceAfterUndo));
	CheckKept(SourceAfterUndo == SourceAtStart, TEXT("After the undo the file reads as at the start"));

	TestTrue(TEXT("Redoes the set"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redoes the move"), GEditor->RedoTransaction());
	const FString SourceAfterRedo = RegenerateSubject(CodeModel, *Class);
	AddInfo(FString::Printf(TEXT("After the redo the file regenerates as:\n%s"), *SourceAfterRedo));
	CheckKept(SourceAfterRedo == SourceAfterEdits, TEXT("After the redo the file reads as after the edits"));

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	return true;
}

/** Undo and redo of an edit of the expression itself: the text and the modified state come back. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionExpressionValueTest, "System.VerseCodeModel.Transaction.ExpressionValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionExpressionValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::OpaqueInitializerUndoTests;

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(UndoSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("init_undo_subject"));
	const TSharedPtr<FVerseCodeModelExpressionValue> Count = Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class->GetMutableField(TEXT("Count"))) : nullptr;
	if (!TestNotNull(TEXT("Count holds an expression"), Count.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateSubject(CodeModel, *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Replace the call")));
		const TSharedPtr<FVerseCodeModelExpr> Replacement = FVerseCodeModelExpr::ParseExprText(TEXT("Abs(-5) + 1"));
		TestTrue(TEXT("The expression is replaced"), Replacement.IsValid() && Count->SetExpression(Replacement.ToSharedRef()).bOk);
	}
	const FString SourceAfterEdit = RegenerateSubject(CodeModel, *Class);
	TestTrue(TEXT("The edit is written"), SourceAfterEdit.Contains(TEXT("Abs(-5) + 1")));

	TestTrue(TEXT("Undoes the edit"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelExpressionValue> Undone = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class->GetMutableField(TEXT("Count")));
	TestTrue(TEXT("The call is back"), Undone.IsValid() && Undone->ToDisplayString() == TEXT("Abs(-4)"));
	TestFalse(TEXT("Unmodified again"), Undone.IsValid() && Undone->IsModified());
	TestEqual(TEXT("The source reads as at the start"), RegenerateSubject(CodeModel, *Class), SourceAtStart);

	TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
	const TSharedPtr<FVerseCodeModelExpressionValue> Redone = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class->GetMutableField(TEXT("Count")));
	TestTrue(TEXT("The edit is back"), Redone.IsValid() && Redone->ToDisplayString() == TEXT("Abs(-5) + 1") && Redone->IsModified());
	TestEqual(TEXT("The source reads as after the edit"), RegenerateSubject(CodeModel, *Class), SourceAfterEdit);

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	return true;
}

/** Undo of a pick under a constrained subtype: the reference comes back, and the declared type keeps its constraint. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionConstrainedSubtypeTest, "System.VerseCodeModel.Transaction.ConstrainedSubtype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionConstrainedSubtypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::OpaqueInitializerUndoTests;

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	const FVerseCodeModelTestScope Scope(TEXT(R"(
		undo_castable<public> := class<castable> {}
		undo_castable_sub<public> := class(undo_castable) {}
		undo_pick_subject<public> := class:
		    Pick<public>:castable_subtype(undo_castable) = undo_castable
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("undo_pick_subject"));
	const TSharedPtr<FVerseCodeModelReferenceValue> Pick = Class.IsValid() ? ResolveMutableValueAs<FVerseCodeModelReferenceValue>(Class->GetMutableField(TEXT("Pick"))) : nullptr;
	if (!TestNotNull(TEXT("Pick holds a reference"), Pick.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateSubject(CodeModel, *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Pick another")));
		TestTrue(TEXT("Another class is picked"), Pick->SetReferencedVersePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("undo_castable_sub"))).bOk);
	}
	const FString SourceAfterEdit = RegenerateSubject(CodeModel, *Class);

	TestTrue(TEXT("Undoes the pick"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelField> Field = Class->GetMutableField(TEXT("Pick")).Pin();
	TestTrue(TEXT("The type keeps its constraint"), Field.IsValid() && Field->GetType().GetSubtypeConstraint() == EVerseCodeModelSubtypeConstraint::Castable);
	TestEqual(TEXT("The source reads as at the start"), RegenerateSubject(CodeModel, *Class), SourceAtStart);
	TestTrue(TEXT("Redoes the pick"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the pick"), RegenerateSubject(CodeModel, *Class), SourceAfterEdit);

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
