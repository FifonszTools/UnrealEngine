// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Shapes/VerseShapeEdits.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

namespace UE::VerseCodeModel::Transactions::ShapeBlockClauseTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** Entries added from block clauses: two rows around an opaque statement, a row inside an `if`, and a class with no block clause. */
constexpr const TCHAR* Snippet = TEXT(R"VCM(
	sbc_entry<public> := class:
	    Label<public>:string = ""
	    Weight<public>:float = 1.0

	sbc_pool<public> := class:
	    var Entries<public>:[]sbc_entry = array{}
	    var Seen<public>:int = 0
	    AddEntry<public>(Entry:sbc_entry)<transacts>:void =
	        set Entries += array{Entry}

	sbc_filled<public> := class(sbc_pool):
	    block:
	        AddEntry(sbc_entry{Label := "sword", Weight := 60.0})
	        set Seen += 1
	        AddEntry(sbc_entry{Label := "shield", Weight := 20.0})

	sbc_guarded<public> := class(sbc_pool):
	    block:
	        if (Entries.Length = 0):
	            AddEntry(sbc_entry{Label := "bow", Weight := 5.0})

	sbc_bare<public> := class(sbc_pool):
)VCM");

static UE::Core::FVersePath ClassPath(const TCHAR* Name)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(Name);
}

/** The entry shape, reading Within; with the hook that adds the block clause Within names when the class has none. */
static bool MakeEntryShape(FAutomationTestBase& Test, const TCHAR* Within, bool bWithClauseHook, FVerseShape& OutShape)
{
	const FString Json = FString::Printf(TEXT(R"VCM({
		"shape": "test_entry", "within": "%s",
		"pattern": "AddEntry(sbc_entry{Label := $Label, Weight := $Weight})",
		"key": ["Label"]%s })VCM"), Within, bWithClauseHook ? TEXT(R"VCM(, "hooks": ["BlockClauseOnCreate"])VCM") : TEXT(""));
	FText Error;
	return Test.TestTrue(FString::Printf(TEXT("The shape within %s reads (%s)"), Within, *Error.ToString()), FVerseShapes::FromJson(Json, OutShape, Error));
}

static FVerseShapeRead ReadClass(const FVerseCodeModel& CodeModel, const TCHAR* ClassName, const FVerseShape& Shape)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath(ClassName)).Pin();
	return Class.IsValid() ? FVerseShapes::Read(*Class, Shape) : FVerseShapeRead();
}

static FString BoundText(const FVerseShapeRead& Read, int32 RowIndex, FName Hole)
{
	const FVerseShapeBinding* Binding = Read.Rows.IsValidIndex(RowIndex) ? Read.Rows[RowIndex].FindBinding(Hole) : nullptr;
	return Binding != nullptr ? FVerseShapes::NormalizeText(Binding->Text) : FString();
}

/** Each block clause's body text, in order: what a shape edit under `block:` changes and undo puts back. */
static TArray<FString> BlockBodies(const FVerseCodeModel& CodeModel, const TCHAR* ClassName)
{
	TArray<FString> Bodies;
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath(ClassName)).Pin();
	for (const TSharedRef<const FVerseCodeModelBlockClause>& Clause : Class.IsValid() ? Class->GetBlockClauses() : TArray<TSharedRef<const FVerseCodeModelBlockClause>>())
	{
		Bodies.Add(Clause->GetBodyText());
	}
	return Bodies;
}

static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse shape block clause test")));
}

static TSharedRef<FVerseCodeModelTransactionContext> MakeTransactions(const FVerseCodeModelTestScope& Scope)
{
	return FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
}

/** The edit stood, is one undo entry, and undo gives the block clauses back as they were. */
static void TestStandsAndUndoes(FAutomationTestBase& Test, const TCHAR* What, const FVerseShapeEditResult& Result, const FVerseCodeModel& CodeModel, const TCHAR* ClassName, const TArray<FString>& BodiesBefore)
{
	Test.TestTrue(FString::Printf(TEXT("%s stands (%s)"), What, *Result.Refusal.ToString()), Result.bOk);
	Test.TestTrue(FString::Printf(TEXT("%s is one undo entry"), What), GEditor->UndoTransaction());
	Test.TestFalse(FString::Printf(TEXT("%s: nothing else to undo"), What), GEditor->Trans->CanUndo());
	Test.TestTrue(FString::Printf(TEXT("%s: undo puts the block clauses back"), What), BlockBodies(CodeModel, ClassName) == BodiesBefore);
}

} // namespace UE::VerseCodeModel::Transactions::ShapeBlockClauseTests

// -----------------------------------------------------------------------------------------------------
// A shape reads the statements of a block clause, and of a block nested in one, as it reads a function body.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeBlockClauseReadTest, "System.VerseCodeModel.ShapeBlockClause.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeBlockClauseReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeBlockClauseTests;

	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape InClause;
	FVerseShape InGuard;
	FVerseShape InSecondClause;
	if (!Scope.ReportCompiled(*this)
		|| !MakeEntryShape(*this, TEXT("block[0]"), false, InClause)
		|| !MakeEntryShape(*this, TEXT("block[0].0.Then"), false, InGuard)
		|| !MakeEntryShape(*this, TEXT("block[1]"), false, InSecondClause))
	{
		return false;
	}
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Filled = Scope.FindSubjectClass(*this, TEXT("sbc_filled"));
	if (!Filled.IsValid() || !TestEqual(TEXT("The filled class has one block clause"), Filled->GetBlockClauses().Num(), 1))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelExpr> Container = FVerseShapes::FindContainer(*Filled, InClause);
	TestTrue(TEXT("The container of block[0] is the block clause's body"), Container.IsValid() && Container.Get() == Filled->GetBlockClauses()[0]->GetBody().Pin().Get());

	const FVerseShapeRead Read = FVerseShapes::Read(*Filled, InClause);
	TestTrue(TEXT("The class has the container"), Read.bHasContainer);
	TestEqual(TEXT("The container's path is the block clause's"), Read.ContainerPath.ToString(), FString(TEXT("block[0]")));
	if (TestEqual(TEXT("Each statement of the block clause is a row"), Read.Rows.Num(), 3))
	{
		TestEqual(TEXT("The first row binds the first entry's label"), BoundText(Read, 0, TEXT("Label")), FString(TEXT("\"sword\"")));
		TestEqual(TEXT("The first row binds the first entry's weight"), BoundText(Read, 0, TEXT("Weight")), FString(TEXT("60.0")));
		TestEqual(TEXT("The first row's key is its label"), Read.Rows[0].Key, FString(TEXT("\"sword\"")));
		TestTrue(TEXT("The statement that is no entry is an opaque row"), Read.Rows[1].IsOpaque() && FVerseShapes::NormalizeText(Read.Rows[1].Text) == TEXT("setSeen+=1"));
		TestEqual(TEXT("The third row binds the second entry's weight"), BoundText(Read, 2, TEXT("Weight")), FString(TEXT("20.0")));
		TestEqual(TEXT("A row's path goes through the block clause"), Read.Rows[2].NodePath.ToString(), FString(TEXT("block[0].2")));
	}

	const FVerseShapeRead Guarded = ReadClass(CodeModel, TEXT("sbc_guarded"), InGuard);
	TestTrue(TEXT("A block under the block clause is a container"), Guarded.bHasContainer && Guarded.ContainerPath.ToString() == TEXT("block[0].0.Then"));
	TestTrue(TEXT("Its statement is a row"), Guarded.Rows.Num() == 1 && BoundText(Guarded, 0, TEXT("Label")) == TEXT("\"bow\""));

	const FVerseShapeRead Bare = ReadClass(CodeModel, TEXT("sbc_bare"), InClause);
	TestTrue(TEXT("A class with no block clause has no container and no rows"), !Bare.bHasContainer && Bare.Rows.IsEmpty());
	const FVerseShapeRead Second = ReadClass(CodeModel, TEXT("sbc_filled"), InSecondClause);
	TestTrue(TEXT("A block clause past the last has no container"), !Second.bHasContainer && Second.Rows.IsEmpty());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Set, Create, Remove and Move write the block clause's statements, each one undo entry, and a save builds.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeBlockClauseEditsTest, "System.VerseCodeModel.ShapeBlockClause.Edits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeBlockClauseEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeBlockClauseTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeEntryShape(*this, TEXT("block[0]"), false, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const UE::Core::FVersePath Filled = ClassPath(TEXT("sbc_filled"));
	const TArray<FString> Before = BlockBodies(CodeModel, TEXT("sbc_filled"));

	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(Transactions, Filled, Shape, 0, TEXT("Weight"), TEXT("75.0"));
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_filled"), Shape);
		TestEqual(TEXT("Set writes the hole"), BoundText(After, 0, TEXT("Weight")), FString(TEXT("75.0")));
		TestTrue(TEXT("Set leaves the other statements as written"), After.Rows.Num() == 3 && After.Rows[1].IsOpaque() && BoundText(After, 2, TEXT("Weight")) == TEXT("20.0"));
		TestStandsAndUndoes(*this, TEXT("Set"), Result, CodeModel, TEXT("sbc_filled"), Before);
	}

	TMap<FName, FString> Bow;
	Bow.Add(TEXT("Label"), TEXT("\"bow\""));
	Bow.Add(TEXT("Weight"), TEXT("5.0"));
	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, Filled, Shape, INDEX_NONE, Bow);
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_filled"), Shape);
		TestEqual(TEXT("Create with no index puts the row last"), Result.RowIndex, 3);
		TestEqual(TEXT("Create's row reads with what was given"), BoundText(After, 3, TEXT("Label")), FString(TEXT("\"bow\"")));
		TestEqual(TEXT("Create's row is keyed by its label"), Result.RowKey, FString(TEXT("\"bow\"")));
		TestStandsAndUndoes(*this, TEXT("Create"), Result, CodeModel, TEXT("sbc_filled"), Before);
	}
	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Remove(Transactions, Filled, Shape, 2);
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_filled"), Shape);
		TestTrue(TEXT("Remove takes the row out and leaves the rest"), After.Rows.Num() == 2 && After.Rows[0].Key == TEXT("\"sword\"") && After.Rows[1].IsOpaque());
		TestEqual(TEXT("Remove's remap drops the removed row and keeps the others in place"), Result.IndexRemap, TArray<int32>({0, 1, INDEX_NONE}));
		TestStandsAndUndoes(*this, TEXT("Remove"), Result, CodeModel, TEXT("sbc_filled"), Before);
	}
	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Move(Transactions, Filled, Shape, 2, 0);
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_filled"), Shape);
		TestEqual(TEXT("Move takes the row to the index"), After.Rows.IsValidIndex(0) ? After.Rows[0].Key : FString(), FString(TEXT("\"shield\"")));
		TestEqual(TEXT("Move's remap sends the moved row first and the others down one"), Result.IndexRemap, TArray<int32>({1, 2, 0}));
		TestStandsAndUndoes(*this, TEXT("Move"), Result, CodeModel, TEXT("sbc_filled"), Before);
	}

	FVerseShape InGuard;
	if (MakeEntryShape(*this, TEXT("block[0].0.Then"), false, InGuard))
	{
		const TArray<FString> GuardedBefore = BlockBodies(CodeModel, TEXT("sbc_guarded"));
		const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(Transactions, ClassPath(TEXT("sbc_guarded")), InGuard, 0, TEXT("Weight"), TEXT("8.0"));
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_guarded"), InGuard);
		TestEqual(TEXT("Set writes a row of a block under the block clause"), BoundText(After, 0, TEXT("Weight")), FString(TEXT("8.0")));
		TestStandsAndUndoes(*this, TEXT("Set under the guard"), Result, CodeModel, TEXT("sbc_guarded"), GuardedBefore);
	}

	// The whole way round: two edits kept, the source a save would write, and a build of it.
	TestTrue(TEXT("A kept Set stands"), FVerseShapeEdits::SetHole(Transactions, Filled, Shape, 0, TEXT("Weight"), TEXT("75.0")).bOk);
	TestTrue(TEXT("A kept Create stands"), FVerseShapeEdits::Create(Transactions, Filled, Shape, INDEX_NONE, Bow).bOk);
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("sbc_filled"));
	FString Source;
	if (Class.IsValid() && Scope.RegenerateSource(*this, TEXT("sbc_filled"), Source))
	{
		const FString Stripped = FVerseShapes::NormalizeText(Source);
		TestTrue(TEXT("The source has the set weight"), Stripped.Contains(TEXT("AddEntry(sbc_entry{Label:=\"sword\",Weight:=75.0})")));
		TestTrue(TEXT("The source has the created entry"), Stripped.Contains(TEXT("AddEntry(sbc_entry{Label:=\"bow\",Weight:=5.0})")));
		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestTrue(TEXT("The class survives the build"), CodeModel.FindClass(Filled).Pin() == Class);
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
			const FVerseShapeRead Built = ReadClass(CodeModel, TEXT("sbc_filled"), Shape);
			TestTrue(TEXT("After the build the rows read as written"), Built.Rows.Num() == 4 && BoundText(Built, 0, TEXT("Weight")) == TEXT("75.0") && BoundText(Built, 3, TEXT("Label")) == TEXT("\"bow\""));
		}
	}

	ResetUndoBuffer();
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Create in a class with no block clause adds the one Within names, through the BlockClauseOnCreate hook.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeBlockClauseCreateClauseTest, "System.VerseCodeModel.ShapeBlockClause.CreateClause", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeBlockClauseCreateClauseTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeBlockClauseTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape WithoutHook;
	FVerseShape WithHook;
	FVerseShape SecondWithHook;
	if (!Scope.ReportCompiled(*this)
		|| !MakeEntryShape(*this, TEXT("block[0]"), false, WithoutHook)
		|| !MakeEntryShape(*this, TEXT("block[0]"), true, WithHook)
		|| !MakeEntryShape(*this, TEXT("block[1]"), true, SecondWithHook))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const UE::Core::FVersePath Bare = ClassPath(TEXT("sbc_bare"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("sbc_bare"));
	if (!Class.IsValid())
	{
		return false;
	}

	TMap<FName, FString> Bow;
	Bow.Add(TEXT("Label"), TEXT("\"bow\""));
	Bow.Add(TEXT("Weight"), TEXT("5.0"));

	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, Bare, WithoutHook, INDEX_NONE, Bow);
		TestFalse(TEXT("Without the hook, Create in a class with no block clause is refused"), Result.bOk);
		TestTrue(FString::Printf(TEXT("The refusal names the container (%s)"), *Result.Refusal.ToString()), Result.Refusal.ToString().Contains(TEXT("block[0]")));
		TestTrue(TEXT("No block clause is added"), Class->GetBlockClauses().IsEmpty());
		TestFalse(TEXT("The refusal records nothing"), GEditor->Trans->CanUndo());
	}
	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, Bare, SecondWithHook, INDEX_NONE, Bow);
		TestFalse(TEXT("The hook adds only the next block clause: block[1] of a class with none is refused"), Result.bOk);
		TestTrue(FString::Printf(TEXT("That refusal names block[1] (%s)"), *Result.Refusal.ToString()), Result.Refusal.ToString().Contains(TEXT("block[1]")));
		TestTrue(TEXT("No block clause is added for it"), Class->GetBlockClauses().IsEmpty());
		TestFalse(TEXT("That refusal records nothing"), GEditor->Trans->CanUndo());
	}
	{
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, Bare, WithHook, INDEX_NONE, Bow);
		const FVerseShapeRead After = ReadClass(CodeModel, TEXT("sbc_bare"), WithHook);
		TestEqual(TEXT("The hook adds the block clause"), Class->GetBlockClauses().Num(), 1);
		TestTrue(TEXT("The new block clause holds the row"), After.bHasContainer && After.Rows.Num() == 1 && BoundText(After, 0, TEXT("Label")) == TEXT("\"bow\""));
		TestEqual(TEXT("The row is the first of the new block clause"), Result.RowIndex, 0);
		TestStandsAndUndoes(*this, TEXT("Create with the hook"), Result, CodeModel, TEXT("sbc_bare"), TArray<FString>());
	}

	TestTrue(TEXT("A kept Create with the hook stands"), FVerseShapeEdits::Create(Transactions, Bare, WithHook, INDEX_NONE, Bow).bOk);
	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("sbc_bare"), Source))
	{
		const FString Stripped = FVerseShapes::NormalizeText(Source);
		TestTrue(TEXT("The source has the class's new block clause and its entry"), Stripped.Contains(TEXT("sbc_bare<public>:=class(sbc_pool):block:AddEntry(sbc_entry{Label:=\"bow\",Weight:=5.0})")));
		if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
		{
			TestTrue(TEXT("The class survives the build"), CodeModel.FindClass(Bare).Pin() == Class);
			TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
			TestEqual(TEXT("The build reads the block clause back"), Class->GetBlockClauses().Num(), 1);

			// Removing the last row leaves the clause, empty: what a save writes for it must still build.
			TestTrue(TEXT("Removing the only row stands"), FVerseShapeEdits::Remove(Transactions, Bare, WithHook, 0).bOk);
			FString Emptied;
			if (Scope.RegenerateSource(*this, TEXT("sbc_bare"), Emptied))
			{
				TestFalse(TEXT("The emptied block clause has no entry left"), FVerseShapes::NormalizeText(Emptied).Contains(TEXT("sbc_bare<public>:=class(sbc_pool):block:AddEntry")));
				TestTrue(TEXT("The class keeps its emptied block clause"), Class->GetBlockClauses().Num() == 1 && Class->GetBlockClauses()[0]->GetBodyText().TrimStartAndEnd().IsEmpty());
				TestTrue(TEXT("The source with an emptied block clause compiles"), Scope.RecompileWithTexts(Emptied));
			}
		}
	}

	ResetUndoBuffer();
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
