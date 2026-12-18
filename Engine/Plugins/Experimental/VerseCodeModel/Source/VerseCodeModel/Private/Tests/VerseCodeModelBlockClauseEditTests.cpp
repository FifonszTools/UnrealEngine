// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::BlockClauseEdit
{
	static const TCHAR* FixtureText = TEXT(
		"bce_subject<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"
		"    Helper<public>():int=\n"
		"        A\n"
		"    block:\n"
		"        set A = A + 2  # second\n"
		"    var B<public>:int = 0\n"
		"    block:\n"
		"        set B = A * 3\n"
		"\n"
		"bce_other<public> := class:\n"
		"    Value<public>:int = 1\n");

	static TArray<FString> BodyTexts(const FVerseCodeModelClass& Class)
	{
		TArray<FString> Texts;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
		{
			Texts.Add(StripWhitespace(BlockClause->GetBodyText()));
		}
		return Texts;
	}

	static TArray<const FVerseCodeModelBlockClause*> Nodes(const FVerseCodeModelClass& Class)
	{
		TArray<const FVerseCodeModelBlockClause*> Result;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
		{
			Result.Add(&BlockClause.Get());
		}
		return Result;
	}

	/** Whether Text spells each of Parts, whitespace apart, each after the one before. */
	static bool ContainsInOrder(const FString& Text, const TArray<FString>& Parts)
	{
		const FString Stripped = StripWhitespace(Text);
		int32 From = 0;
		for (const FString& Part : Parts)
		{
			const FString StrippedPart = StripWhitespace(Part);
			const int32 Found = Stripped.Find(StrippedPart, ESearchCase::CaseSensitive, ESearchDir::FromStart, From);
			if (Found == INDEX_NONE)
			{
				return false;
			}
			From = Found + StrippedPart.Len();
		}
		return true;
	}

	/** Whether every line of Before is a line of After, byte for byte, in the same order: After only gained lines. */
	static bool KeepsEveryLine(const FString& After, const FString& Before)
	{
		TArray<FString> AfterLines;
		After.ParseIntoArrayLines(AfterLines, /*bCullEmpty*/ true);
		TArray<FString> BeforeLines;
		Before.ParseIntoArrayLines(BeforeLines, /*bCullEmpty*/ true);

		int32 AfterIndex = 0;
		for (const FString& Line : BeforeLines)
		{
			while (AfterIndex < AfterLines.Num() && AfterLines[AfterIndex] != Line)
			{
				++AfterIndex;
			}
			if (AfterIndex == AfterLines.Num())
			{
				return false;
			}
			++AfterIndex;
		}
		return true;
	}

	/** The fixture's body with Bodies laid, in order, over its three block clause places; any further ones go at the end. */
	static TArray<FString> FileOrder(const TArray<FString>& Bodies)
	{
		TArray<FString> Order = { TEXT("bce_subject<public> := class:"), TEXT("var A<public>:int = 0") };
		const TArray<FString> MembersAfterPlace = { TEXT("Helper<public>():int ="), TEXT("var B<public>:int = 0") };
		for (int32 Index = 0; Index < Bodies.Num(); ++Index)
		{
			Order.Add(TEXT("block:"));
			Order.Add(Bodies[Index]);
			if (MembersAfterPlace.IsValidIndex(Index))
			{
				Order.Add(MembersAfterPlace[Index]);
			}
		}
		for (int32 Index = Bodies.Num(); Index < MembersAfterPlace.Num(); ++Index)
		{
			Order.Add(MembersAfterPlace[Index]);
		}
		Order.Add(TEXT("bce_other<public> := class:"));
		Order.Add(TEXT("Value<public>:int = 1"));
		return Order;
	}

	/** Regenerates the file, builds it, and checks that the block clauses run in the order of Bodies with nothing left modified. */
	static bool SaveAndBuild(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, const FString& ClassName, FVerseCodeModelClass& Class, const TCHAR* What, const TArray<FString>& Bodies, FString& InOutFileText)
	{
		TArray<FString> StrippedBodies;
		for (const FString& Body : Bodies)
		{
			StrippedBodies.Add(StripWhitespace(Body));
		}

		Test.TestTrue(*FString::Printf(TEXT("%s: the class lists its block clauses in the edited order"), What), BodyTexts(Class) == StrippedBodies);
		Test.TestTrue(*FString::Printf(TEXT("%s: the class is modified"), What), Class.IsModified());

		const TArray<const FVerseCodeModelBlockClause*> NodesBefore = Nodes(Class);
		FString Regenerated;
		if (!Scope.RegenerateSource(Test, ClassName, Regenerated))
		{
			return false;
		}

		Test.AddInfo(FString::Printf(TEXT("%s:\n%s"), What, *Regenerated));
		Test.TestTrue(*FString::Printf(TEXT("%s: the file has the block clauses in the edited order, over the places block clauses had, with every field and function where it was"), What),
			ContainsInOrder(Regenerated, FileOrder(Bodies)));
		if (!Test.TestTrue(*FString::Printf(TEXT("%s: the regenerated file compiles"), What), Scope.RecompileWithTexts(Regenerated)))
		{
			return false;
		}

		Test.TestTrue(*FString::Printf(TEXT("%s: the same block clause nodes are back after the build, in the same order"), What), Nodes(Class) == NodesBefore);
		Test.TestTrue(*FString::Printf(TEXT("%s: with the same bodies"), What), BodyTexts(Class) == StrippedBodies);
		Test.TestFalse(*FString::Printf(TEXT("%s: nothing is left modified"), What), Class.IsModified());
		InOutFileText = Regenerated;
		return true;
	}
}

// -----------------------------------------------------------------------------------------------------
// With three block clauses: one added first, in the middle and last, the last moved to the front, the middle one
// removed, each saved and built.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseEditOrderTest, "System.VerseCodeModel.BlockClause.EditOrder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseEditOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClauseEdit::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bce_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString One = TEXT("set A = 1");
	const FString Two = TEXT("set A = A + 2  # second");
	const FString Three = TEXT("set B = A * 3");
	const FString First = TEXT("set A = 10");
	const FString Middle = TEXT("set B = 20");
	const FString Last = TEXT("set B = B + 30");

	FString FileText;
	if (!Scope.RegenerateSource(*this, TEXT("bce_subject"), FileText))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelBlockClause> AddedFirst = Subject->AddBlockClause(First, 0).Pin();
	if (!TestNotNull(TEXT("A block clause is added first"), AddedFirst.Get()))
	{
		return false;
	}
	TestEqual(TEXT("The added clause is at position 0"), AddedFirst->GetIndex(), 0);
	TestTrue(TEXT("The added clause is the next save's to write"), AddedFirst->GetWriteIntent() == EVerseCodeModelWriteIntent::Insert && AddedFirst->IsModified());
	TestTrue(TEXT("The clauses it pushed down are no longer where the source has them"), Subject->GetBlockClauses()[1]->IsModified());
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Added first"), { First, One, Two, Three }, FileText))
	{
		return false;
	}
	TestTrue(TEXT("The clause added first is kept once built"), AddedFirst->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);

	TestTrue(TEXT("A block clause is added in the middle"), Subject->AddBlockClause(Middle, 2).IsValid());
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Added in the middle"), { First, One, Middle, Two, Three }, FileText))
	{
		return false;
	}

	const FString FileBeforeLast = FileText;
	const TSharedPtr<FVerseCodeModelBlockClause> AddedLast = Subject->AddBlockClause(Last).Pin();
	if (!TestNotNull(TEXT("A block clause is added last"), AddedLast.Get()))
	{
		return false;
	}
	TestEqual(TEXT("A clause added at no position is the last one"), AddedLast->GetIndex(), 5);
	TestFalse(TEXT("Adding last leaves the other clauses unmodified"), Subject->GetBlockClauses()[4]->IsModified());
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Added last"), { First, One, Middle, Two, Three, Last }, FileText))
	{
		return false;
	}
	TestTrue(TEXT("Adding last keeps every line the file had, byte for byte"), BlockClauseEdit::KeepsEveryLine(FileText, FileBeforeLast));

	TestTrue(TEXT("The last block clause moves to the front"), Subject->MoveBlockClause(5, 0).bOk);
	TestTrue(TEXT("The moved clause is the same node, now first"), &Subject->GetBlockClauses()[0].Get() == AddedLast.Get() && AddedLast->GetIndex() == 0);
	TestTrue(TEXT("A moved clause is still the source's, and modified by its place alone"), AddedLast->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep && AddedLast->IsModified());
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Moved to the front"), { Last, First, One, Middle, Two, Three }, FileText))
	{
		return false;
	}

	const TSharedRef<const FVerseCodeModelBlockClause> Removed = Subject->GetBlockClauses()[3];
	TestTrue(TEXT("The middle block clause is removed"), Subject->RemoveBlockClause(3).bOk);
	TestTrue(TEXT("A removed clause has no class and no position"), Removed->GetParentNode() == nullptr && Removed->GetIndex() == INDEX_NONE);
	TestFalse(TEXT("A removed clause hands out no body"), Removed->GetBody().IsValid());
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Removed the middle one"), { Last, First, One, Two, Three }, FileText))
	{
		return false;
	}

	bool bRemovedAll = true;
	for (int32 Removal = 0; bRemovedAll && Removal < 5; ++Removal)
	{
		bRemovedAll = Subject->RemoveBlockClause(0).bOk;
	}
	TestTrue(TEXT("Every block clause is removed"), bRemovedAll);
	if (!BlockClauseEdit::SaveAndBuild(*this, Scope, TEXT("bce_subject"), *Subject, TEXT("Removed all"), {}, FileText))
	{
		return false;
	}
	TestFalse(TEXT("No block clause is left in the file"), FileText.Contains(TEXT("block")));

	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A block clause's body is edited as text and as a tree, and the edit is written.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseEditBodyTest, "System.VerseCodeModel.BlockClause.EditBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseEditBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClauseEdit::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bce_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	FString FileAtStart;
	if (!Scope.RegenerateSource(*this, TEXT("bce_subject"), FileAtStart))
	{
		return false;
	}

	const TArray<TSharedRef<FVerseCodeModelBlockClause>> BlockClauses = Subject->GetMutableBlockClauses();
	if (!TestEqual(TEXT("Three block clauses"), BlockClauses.Num(), 3))
	{
		return false;
	}

	TestTrue(TEXT("The same body is taken"), BlockClauses[0]->SetBodyText(TEXT("set A = 1")));
	TestFalse(TEXT("And is not an edit"), BlockClauses[0]->IsModified() || Subject->IsModified());
	TestFalse(TEXT("Text that is not statements is refused"), BlockClauses[0]->SetBodyText(TEXT("set A = (")));
	TestTrue(TEXT("And leaves the body as it was"), StripWhitespace(BlockClauses[0]->GetBodyText()) == TEXT("setA=1") && !Subject->IsModified());

	const TSharedPtr<const FVerseCodeModelBlockExpr> TreeBefore = BlockClauses[0]->GetBody().Pin();
	TestTrue(TEXT("A new body is taken"), BlockClauses[0]->SetBodyText(TEXT("set A = 5\nset A = A + 1")));
	TestEqual(TEXT("The body reads as set"), StripWhitespace(BlockClauses[0]->GetBodyText()), FString(TEXT("setA=5setA=A+1")));
	TestTrue(TEXT("The clause is rewritten by the next save"), BlockClauses[0]->GetWriteIntent() == EVerseCodeModelWriteIntent::Rewrite && BlockClauses[0]->IsModified());
	TestTrue(TEXT("The tree of the previous text is let go"), TreeBefore.IsValid() && TreeBefore->GetParentNode() == nullptr);
	const TSharedPtr<const FVerseCodeModelBlockExpr> TreeAfter = BlockClauses[0]->GetBody().Pin();
	TestTrue(TEXT("The tree reads the new text"), TreeAfter.IsValid() && TreeAfter->GetStatements().Num() == 2);

	const TSharedPtr<FVerseCodeModelBlockExpr> Body = BlockClauses[2]->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Statement = BlockClauses[2]->ParseExpr(TEXT("set A = B + 4"));
	if (!TestNotNull(TEXT("The third block clause has a body tree"), Body.Get()) || !TestNotNull(TEXT("A statement parses in the block clause"), Statement.Get()))
	{
		return false;
	}

	TestTrue(TEXT("A detached statement is edited freely before it is inserted"), Statement->SetPrefixComment(TEXT("then A")));
	TestTrue(TEXT("The statement is inserted into the block clause's body"), Body->InsertStatement(1, Statement.ToSharedRef()));
	TestTrue(TEXT("The body text follows the tree"), BlockClauseEdit::ContainsInOrder(BlockClauses[2]->GetBodyText(), { TEXT("set B = A * 3"), TEXT("# then A"), TEXT("set A = B + 4") }));
	TestTrue(TEXT("The tree stays the body's tree"), BlockClauses[2]->GetBody().Pin() == Body);
	TestTrue(TEXT("A tree edit makes the clause rewritten by the next save"), BlockClauses[2]->GetWriteIntent() == EVerseCodeModelWriteIntent::Rewrite);

	TArray<TSharedRef<FVerseCodeModelExpr>> Parsed;
	TestTrue(TEXT("Statements parse in the block clause"), BlockClauses[2]->ParseStatements(TEXT("set A = 1\nset B = 2"), Parsed) && Parsed.Num() == 2);
	const UE::Core::FVersePath FieldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bce_subject/A"));
	TestTrue(TEXT("A block clause may read a field of its class"), BlockClauses[2]->CanRead(FieldPath).bAllowed);
	const TSharedPtr<FVerseCodeModelIdentifierExpr> Identifier = BlockClauses[2]->MakeIdentifier(FieldPath);
	TestTrue(TEXT("A block clause names a field of its class by its simple name"), Identifier.IsValid() && Identifier->GetName() == TEXT("A"));
	const UE::Core::FVersePath OtherPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bce_other"));
	TestTrue(TEXT("A block clause may construct a class of its module"), BlockClauses[2]->CanConstruct(OtherPath).bAllowed);
	const TSharedPtr<FVerseCodeModelArchetypeExpr> Archetype = BlockClauses[2]->MakeArchetype(OtherPath);
	TestTrue(TEXT("And spells its archetype"), Archetype.IsValid() && Archetype->GetTypeText() == TEXT("bce_other"));

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClauseEdit::Nodes(*Subject);
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bce_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Edited bodies:\n%s"), *Regenerated));
	TestTrue(TEXT("The file has the edited bodies in their places and the members where they were"), BlockClauseEdit::ContainsInOrder(Regenerated, {
		TEXT("var A<public>:int = 0"),
		TEXT("block:"), TEXT("set A = 5"), TEXT("set A = A + 1"),
		TEXT("Helper<public>():int ="),
		TEXT("block:"), TEXT("set A = A + 2"), TEXT("# second"),
		TEXT("var B<public>:int = 0"),
		TEXT("block:"), TEXT("set B = A * 3"), TEXT("# then A"), TEXT("set A = B + 4"),
		TEXT("bce_other<public> := class:") }));

	TArray<FString> LinesAtStart;
	FileAtStart.ParseIntoArrayLines(LinesAtStart);
	TArray<FString> Lines;
	Regenerated.ParseIntoArrayLines(Lines);
	const FString* UntouchedAtStart = LinesAtStart.FindByPredicate([](const FString& Line) { return Line.Contains(TEXT("# second")); });
	const FString* Untouched = Lines.FindByPredicate([](const FString& Line) { return Line.Contains(TEXT("# second")); });
	TestTrue(TEXT("The block clause nobody edited is written byte for byte as it was"), UntouchedAtStart != nullptr && Untouched != nullptr && *UntouchedAtStart == *Untouched);

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same block clause nodes are back after the build"), BlockClauseEdit::Nodes(*Subject) == NodesBefore);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestTrue(TEXT("The edited clauses are kept again"), BlockClauses[0]->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep && BlockClauses[2]->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	const TSharedPtr<const FVerseCodeModelBlockExpr> Built = BlockClauses[2]->GetBody().Pin();
	TestTrue(TEXT("The built tree has the inserted statement, with its comment"), Built.IsValid() && Built->GetStatements().Num() == 2 && Built->GetStatements()[1].Pin()->GetPrefixComment() == TEXT("then A"));

	const TSharedPtr<FVerseCodeModelBlockExpr> HeldBody = BlockClauses[1]->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Extra = BlockClauses[1]->ParseExpr(TEXT("set A = 0"));
	TestTrue(TEXT("The second block clause is removed"), Subject->RemoveBlockClause(1).bOk);
	TestFalse(TEXT("A tree edit under a removed block clause is refused"), HeldBody.IsValid() && Extra.IsValid() && HeldBody->InsertStatement(0, Extra.ToSharedRef()));
	TestFalse(TEXT("A removed block clause refuses a new body"), BlockClauses[1]->SetBodyText(TEXT("set A = 0")));
	TestEqual(TEXT("And keeps the body it had"), StripWhitespace(BlockClauses[1]->GetBodyText()), FString(TEXT("setA=A+2#second")));

	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// What an edit refuses, each with its reason, and what Validation answers without making the edit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseEditRefusalsTest, "System.VerseCodeModel.BlockClause.EditRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseEditRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bcr_class<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"
		"\n"
		"bcr_unheld<public> := class:\n"
		"    Value<public>:int = 1\n"
		"\n"
		"bcr_contract<public> := interface:\n"
		"    Label<public>:string = \"unnamed\"\n"
		"\n"
		"bcr_unheld_contract<public> := interface:\n"
		"    Label<public>:string = \"unnamed\"\n"
		"\n"
		"bcr_record<public> := struct:\n"
		"    Size<public>:int = 0\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const FVerseCodeModelValidation& Validation = CodeModel.Validation();

	// Before anything is held: answered from the program, with no class extracted.
	const UE::Core::FVersePath UnheldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bcr_unheld"));
	const UE::Core::FVersePath UnheldContractPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bcr_unheld_contract"));
	TestTrue(TEXT("A class nobody holds may take a block clause"), Validation.CanAddBlockClause(UnheldPath).bAllowed);
	const FVerseCodeModelAccessCheck UnheldContract = Validation.CanAddBlockClause(UnheldContractPath);
	TestTrue(TEXT("An interface nobody holds may not, and the reason says it is an interface"), !UnheldContract.bAllowed && UnheldContract.Reason.Contains(TEXT("interface")));
	TestFalse(TEXT("Asking did not make the model hold either"), CodeModel.Held().FindClass(UnheldPath).IsValid() || CodeModel.Held().FindClass(UnheldContractPath).IsValid());
	const FVerseCodeModelAccessCheck NoClass = Validation.CanAddBlockClause(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bcr_class/A")));
	TestTrue(TEXT("A path that names no class may not, and the reason says so"), !NoClass.bAllowed && NoClass.Reason.Contains(TEXT("not a class")));

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("bcr_class"));
	const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("bcr_contract"));
	const TSharedPtr<FVerseCodeModelClass> Record = Scope.FindSubjectClass(*this, TEXT("bcr_record"));
	if (!Class.IsValid() || !Contract.IsValid() || !Record.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A class may take a block clause"), Validation.CanAddBlockClause(Class->GetVersePath()).bAllowed && Class->CanAddBlockClause().bOk);

	const TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> OnInterface = Contract->AddBlockClause(TEXT("set A = 1"));
	TestTrue(TEXT("An interface refuses a block clause, and the reason says it is an interface"), !OnInterface.IsValid() && OnInterface.Reason.ToString().Contains(TEXT("is an interface, and only a class may hold a block clause")));
	const FVerseCodeModelAccessCheck InterfaceCheck = Validation.CanAddBlockClause(Contract->GetVersePath());
	TestTrue(TEXT("Validation answers the same for the interface"), !InterfaceCheck.bAllowed && InterfaceCheck.Reason == OnInterface.Reason.ToString());
	TestTrue(TEXT("The interface is untouched"), Contract->GetBlockClauses().IsEmpty() && !Contract->IsModified());

	const TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> OnStruct = Record->AddBlockClause(TEXT("set Size = 1"));
	TestTrue(TEXT("A struct refuses a block clause, and the reason says it is a struct"), !OnStruct.IsValid() && OnStruct.Reason.ToString().Contains(TEXT("is a struct, and only a class may hold a block clause")));
	const FVerseCodeModelAccessCheck StructCheck = Validation.CanAddBlockClause(Record->GetVersePath());
	TestTrue(TEXT("Validation answers the same for the struct"), !StructCheck.bAllowed && StructCheck.Reason == OnStruct.Reason.ToString());
	TestTrue(TEXT("The struct is untouched"), Record->GetBlockClauses().IsEmpty() && !Record->IsModified());

	const TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> BadText = Class->AddBlockClause(TEXT("set A = ("));
	TestTrue(TEXT("Text that is not statements is refused, with a reason"), !BadText.IsValid() && !BadText.Reason.IsEmpty());
	const TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> BadIndex = Class->AddBlockClause(TEXT("set A = 2"), 2);
	TestTrue(TEXT("A position past the end is refused, and the reason says how many there are"), !BadIndex.IsValid() && BadIndex.Reason.ToString().Contains(TEXT("it has 1")));
	TestFalse(TEXT("A negative position is refused"), Class->AddBlockClause(TEXT("set A = 2"), -2).IsValid());

	const FVerseCodeModelResult BadRemove = Class->RemoveBlockClause(1);
	TestTrue(TEXT("Removing where there is no block clause is refused, with the reason"), !BadRemove.bOk && BadRemove.Reason.ToString().Contains(TEXT("has no block clause at 1")));
	TestFalse(TEXT("Moving from where there is no block clause is refused"), Class->MoveBlockClause(1, 0).bOk);
	TestFalse(TEXT("Moving to where there is no block clause is refused"), Class->MoveBlockClause(0, 1).bOk);
	TestTrue(TEXT("The refusals left the class as it was"), Class->GetBlockClauses().Num() == 1 && !Class->IsModified());

	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bcr_added_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
	if (TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		const FVerseCodeModelAccessCheck AddedCheck = Validation.CanAddBlockClause(AddedPath);
		TestTrue(TEXT("A class no build has seen may take a block clause, unverified"), AddedCheck.bAllowed && AddedCheck.bUnverified);
	}

	TestTrue(TEXT("The class is removed"), CodeModel.RemoveClass(Class->GetVersePath()).bOk);
	const FVerseCodeModelAccessCheck RemovedCheck = Validation.CanAddBlockClause(Class->GetVersePath());
	TestTrue(TEXT("A class on its way out may take none, and the reason says so"), !RemovedCheck.bAllowed && RemovedCheck.Reason.Contains(TEXT("is being removed")));
	TestFalse(TEXT("Nor does the class itself take one"), Class->AddBlockClause(TEXT("set A = 2")).IsValid());

	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A build without a save puts the block clauses back; a failed build keeps the edits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseEditBuildsTest, "System.VerseCodeModel.BlockClause.EditBuilds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseEditBuildsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClauseEdit::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bce_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TArray<const FVerseCodeModelBlockClause*> SourceNodes = BlockClauseEdit::Nodes(*Subject);
	const TArray<FString> SourceBodies = BlockClauseEdit::BodyTexts(*Subject);

	const auto Edit = [this, &Subject]()
	{
		TestTrue(TEXT("A block clause is added"), Subject->AddBlockClause(TEXT("set B = 7"), 1).IsValid());
		TestTrue(TEXT("A block clause is moved"), Subject->MoveBlockClause(3, 0).bOk);
		TestTrue(TEXT("A block clause is removed"), Subject->RemoveBlockClause(2).bOk);
		TestTrue(TEXT("A body is edited"), Subject->GetMutableBlockClauses()[2]->SetBodyText(TEXT("set A = 8")));
	};
	const TArray<FString> EditedBodies = { TEXT("setB=A*3"), TEXT("setA=1"), TEXT("setA=8") };

	Edit();
	TestTrue(TEXT("The edits show in the class"), BlockClauseEdit::BodyTexts(*Subject) == EditedBodies && Subject->IsModified());
	if (!TestTrue(TEXT("The unchanged source builds again"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("A build without a save puts the block clauses back, in the source's order"), BlockClauseEdit::BodyTexts(*Subject) == SourceBodies);
	TestTrue(TEXT("Each position is re-read into the node that held it, as far as the model had one"),
		BlockClauseEdit::Nodes(*Subject).Num() == 3 && BlockClauseEdit::Nodes(*Subject)[0] == SourceNodes[2] && BlockClauseEdit::Nodes(*Subject)[1] == SourceNodes[0]);
	TestFalse(TEXT("Nothing is modified after it"), Subject->IsModified());

	Edit();
	const TArray<const FVerseCodeModelBlockClause*> EditedNodes = BlockClauseEdit::Nodes(*Subject);
	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}

	TestTrue(TEXT("A failed build keeps the edits, in the same nodes"), BlockClauseEdit::BodyTexts(*Subject) == EditedBodies && BlockClauseEdit::Nodes(*Subject) == EditedNodes && Subject->IsModified());

	if (!TestTrue(TEXT("The source builds again"), Scope.Recompile()))
	{
		return false;
	}
	Edit();
	TestTrue(TEXT("The edits are discarded"), Scope.GetMutableCodeModel().DiscardEdits().bOk);
	TestTrue(TEXT("Discarding the edits puts the block clauses back as the source has them, not modified"), BlockClauseEdit::BodyTexts(*Subject) == SourceBodies && !Subject->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Block clause edits work on a class no build has seen and on a renamed class.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseEditAddedAndRenamedTest, "System.VerseCodeModel.BlockClause.EditAddedAndRenamed", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseEditAddedAndRenamedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(BlockClauseEdit::FixtureText, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bce_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	// An added class, which no build has seen.
	const FString AddedName = TEXT("bce_added_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(AddedName);
	if (!TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("The added class is open"), Added.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The added class takes a block clause"), Added->AddBlockClause(TEXT("Print(\"second\")")).IsValid());
	TestTrue(TEXT("And another before it"), Added->AddBlockClause(TEXT("Print(\"first\")"), 0).IsValid());
	TestTrue(TEXT("And a third"), Added->AddBlockClause(TEXT("Print(\"third\")")).IsValid());
	TestTrue(TEXT("The third moves to the front"), Added->MoveBlockClause(2, 0).bOk);
	TestTrue(TEXT("The last is removed"), Added->RemoveBlockClause(2).bOk);
	TestTrue(TEXT("A body of the added class is edited"), Added->GetMutableBlockClauses()[1]->SetBodyText(TEXT("Print(\"one\")")));
	const TArray<FString> AddedBodies = { TEXT("Print(\"third\")"), TEXT("Print(\"one\")") };
	TestTrue(TEXT("The added class lists its block clauses as edited"), BlockClauseEdit::BodyTexts(*Added) == AddedBodies);

	const UE::Core::FVersePath RenamedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bce_renamed"));
	const TArray<FString> SourceBodies = BlockClauseEdit::BodyTexts(*Subject);
	const TArray<FString> RenamedBodies = { TEXT("setA=11"), TEXT("setA=40"), TEXT("setA=A+2#second") };
	const auto RenameAndEdit = [&]()
	{
		TestEqual(TEXT("The subject is renamed"), CodeModel.RenameClass(Subject->GetVersePath(), TEXT("bce_renamed")), RenamedPath);
		TestEqual(TEXT("A renamed class keeps its block clauses"), Subject->GetBlockClauses().Num(), 3);
		TestTrue(TEXT("The renamed class takes a block clause"), Subject->AddBlockClause(TEXT("set A = 40"), 1).IsValid());
		TestTrue(TEXT("A body of the renamed class is edited"), Subject->GetMutableBlockClauses()[0]->SetBodyText(TEXT("set A = 11")));
		TestTrue(TEXT("A block clause of the renamed class is removed"), Subject->RemoveBlockClause(3).bOk);
		TestTrue(TEXT("The renamed class lists its block clauses as edited"), BlockClauseEdit::BodyTexts(*Subject) == RenamedBodies);
	};

	RenameAndEdit();
	TestTrue(TEXT("Validation finds the renamed class at its new path"), CodeModel.Validation().CanAddBlockClause(RenamedPath).bAllowed);
	const FVerseCodeModelAccessCheck OldPathCheck = CodeModel.Validation().CanAddBlockClause(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bce_subject")));
	TestTrue(TEXT("And no class at the path the rename moved it away from, which only the program still has"), !OldPathCheck.bAllowed && OldPathCheck.Reason.Contains(TEXT("not a class the model has")));

	const TArray<const FVerseCodeModelBlockClause*> AddedNodes = BlockClauseEdit::Nodes(*Added);
	const TArray<const FVerseCodeModelBlockClause*> RenamedNodes = BlockClauseEdit::Nodes(*Subject);
	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}
	TestTrue(TEXT("A failed build keeps the block clause edits of the added class and of the renamed class, in the same nodes"),
		BlockClauseEdit::Nodes(*Added) == AddedNodes && BlockClauseEdit::BodyTexts(*Added) == AddedBodies && BlockClauseEdit::Nodes(*Subject) == RenamedNodes && BlockClauseEdit::BodyTexts(*Subject) == RenamedBodies);
	if (!TestTrue(TEXT("The source builds again"), Scope.Recompile()))
	{
		return false;
	}
	TestTrue(TEXT("A build without a save puts the rename back and the class's block clauses with it, as the source has them"),
		Subject->GetVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bce_subject")) && BlockClauseEdit::BodyTexts(*Subject) == SourceBodies && !Subject->IsModified());
	TestTrue(TEXT("The added class, which no file declares yet, keeps its block clauses for the save to write"),
		CodeModel.Held().FindClass(AddedPath).Pin() == Added && BlockClauseEdit::Nodes(*Added) == AddedNodes && BlockClauseEdit::BodyTexts(*Added) == AddedBodies);

	RenameAndEdit();
	const TArray<const FVerseCodeModelBlockClause*> RenamedNodesToSave = BlockClauseEdit::Nodes(*Subject);
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bce_renamed"), Regenerated))
	{
		return false;
	}

	FString RegeneratedAdded;
	if (!TestTrue(TEXT("The added class's file regenerates"), CodeModel.Source().RegenerateClassSourceText(AddedPath, RegeneratedAdded)))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Renamed:\n%s\nAdded:\n%s"), *Regenerated, *RegeneratedAdded));
	TestTrue(TEXT("The file has the renamed class's block clauses as edited, over two of the three places"), BlockClauseEdit::ContainsInOrder(Regenerated, {
		TEXT("bce_renamed<public> := class:"),
		TEXT("var A<public>:int = 0"),
		TEXT("block:"), TEXT("set A = 11"),
		TEXT("Helper<public>():int ="),
		TEXT("block:"), TEXT("set A = 40"),
		TEXT("var B<public>:int = 0"),
		TEXT("block:"), TEXT("set A = A + 2"),
		TEXT("bce_other<public> := class:") }));
	TestTrue(TEXT("The added class's file has its block clauses after its header"), BlockClauseEdit::ContainsInOrder(RegeneratedAdded, {
		AddedName + TEXT("<public> := class:"),
		TEXT("block:"), TEXT("Print(\"third\")"),
		TEXT("block:"), TEXT("Print(\"one\")") }));
	TestFalse(TEXT("The removed bodies are gone"), Regenerated.Contains(TEXT("A * 3")) || RegeneratedAdded.Contains(TEXT("\"second\"")));

	if (!TestTrue(TEXT("The regenerated files compile"), Scope.RecompileWithClassFiles(Regenerated, { AddedPath })))
	{
		return false;
	}

	TestTrue(TEXT("The added class survives the build with the same block clause nodes"), CodeModel.FindClass(AddedPath).Pin() == Added && BlockClauseEdit::Nodes(*Added) == AddedNodes);
	TestTrue(TEXT("The renamed class survives the build with the same block clause nodes"), CodeModel.FindClass(RenamedPath).Pin() == Subject && BlockClauseEdit::Nodes(*Subject) == RenamedNodesToSave);
	TestTrue(TEXT("Both list their block clauses as edited"), BlockClauseEdit::BodyTexts(*Added) == AddedBodies && BlockClauseEdit::BodyTexts(*Subject) == RenamedBodies);
	TestFalse(TEXT("Neither is left modified"), Added->IsModified() || Subject->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Bodies with nested blocks and comments, and comments above a clause, go all the way round every path that prints a
// block clause from the model.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseNestedBodiesTest, "System.VerseCodeModel.BlockClause.NestedBodies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseNestedBodiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bcn_subject<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    var B<public>:int = 0\n"
		"    # first clause\n"
		"    block:\n"
		"        set A = 1\n"
		"    Helper<public>():int=\n"
		"        A\n"
		"    # second clause\n"
		"    block:\n"
		"        # decide\n"
		"        if (A > 5):\n"
		"            set A = 0\n"
		"        else:\n"
		"            set A = 1\n"
		"        # always\n"
		"        set B = 2\n"
		"        for (I := 0..2):\n"
		"            set B = B + I\n"
		"\n"
		"bcn_braces<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block {}\n"
		"    block:\n"
		"        set A = 1\n"
		"    block {set A = 2; set A = 3}\n"), { TEXT(
		"bcn_filler<public> := class:\n"
		"    Unused<public>:int = 0\n") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bcn_subject"));
	const TSharedPtr<FVerseCodeModelClass> Braces = Scope.FindSubjectClass(*this, TEXT("bcn_braces"));
	if (!Subject.IsValid() || !Braces.IsValid())
	{
		return false;
	}

	const FString NestedText = TEXT("# decide\nif (A > 5):\n    set A = 0\nelse:\n    set A = 1\n# always\nset B = 2\nfor(I := 0..2):\n    set B = B + I");
	const TSharedRef<FVerseCodeModelBlockClause> Nested = Subject->GetMutableBlockClauses()[1];
	TestEqual(TEXT("A nested body reads at no indentation, each nested line indented relative to its statement"), Nested->GetBodyText(), NestedText);
	const auto StatementNum = [](const FVerseCodeModelBlockClause& BlockClause)
	{
		const TSharedPtr<const FVerseCodeModelBlockExpr> Body = BlockClause.GetBody().Pin();
		return Body.IsValid() ? Body->GetStatements().Num() : INDEX_NONE;
	};
	TestEqual(TEXT("Its tree has the three statements"), StatementNum(*Nested), 3);
	TestTrue(TEXT("The body's own text is taken back as the same body"), Nested->SetBodyText(Nested->GetBodyText()) && !Subject->IsModified());

	FString Declaration;
	if (TestTrue(TEXT("The declaration text of a class with a nested body builds"), CodeModel.Text().BuildClassDeclarationText(Subject->GetVersePath(), Declaration)))
	{
		TestTrue(TEXT("The declaration text keeps the statement after the if beside it, not under it"), Declaration.Contains(TEXT("\n        else:\n            set A = 1\n        # always\n        set B = 2\n        for(I := 0..2):\n            set B = B + I")));
	}

	const FString CopyName = TEXT("bcn_copy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath CopyPath = FVerseCodeModelTestScope::MakeTestVersePath(CopyName);
	if (!TestTrue(TEXT("The exported class imports at a new path"), CodeModel.Text().ImportClassText(CodeModel.Text().ExportClassText(Subject->GetVersePath()), CopyPath).bOk))
	{
		return false;
	}
	const TSharedPtr<FVerseCodeModelClass> Copy = CodeModel.FindClass(CopyPath).Pin();
	if (!TestNotNull(TEXT("The new class is open"), Copy.Get()) || !TestEqual(TEXT("With both block clauses"), Copy->GetBlockClauses().Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("The imported nested body reads as the one it was copied from"), Copy->GetBlockClauses()[1]->GetBodyText(), NestedText);
	TestEqual(TEXT("And has the three statements"), StatementNum(*Copy->GetBlockClauses()[1]), 3);
	FString CopySource;
	TestTrue(TEXT("The new class's source regenerates"), CodeModel.Source().RegenerateClassSourceText(CopyPath, CopySource));

	const TSharedPtr<FVerseCodeModelBlockClause> Added = Subject->AddBlockClause(TEXT("if (B > 5):\n    set B = 0\n# after the if\nset A = 2")).Pin();
	if (!TestNotNull(TEXT("A block clause with an if and a statement after it is added"), Added.Get()))
	{
		return false;
	}
	TestEqual(TEXT("The added body keeps the statement after the if beside it"), Added->GetBodyText(), FString(TEXT("if (B > 5):\n    set B = 0\n# after the if\nset A = 2")));
	TestEqual(TEXT("And reads as two statements"), StatementNum(*Added), 2);
	TestTrue(TEXT("A body with an if and an else is set"), Subject->GetMutableBlockClauses()[0]->SetBodyText(TEXT("if (A > 3):\n    set A = 3\nelse:\n    set A = 4")));
	TestEqual(TEXT("The set body reads as given"), Subject->GetBlockClauses()[0]->GetBodyText(), FString(TEXT("if (A > 3):\n    set A = 3\nelse:\n    set A = 4")));

	const TSharedPtr<FVerseCodeModelBlockExpr> NestedBody = Nested->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Statement = Nested->ParseExpr(TEXT("set B = 7"));
	TestTrue(TEXT("A statement is inserted into the nested body"), NestedBody.IsValid() && Statement.IsValid() && NestedBody->InsertStatement(1, Statement.ToSharedRef()));
	TestEqual(TEXT("The body text follows, nested lines still under their statements"), Nested->GetBodyText(), FString(TEXT("# decide\nif (A > 5):\n    set A = 0\nelse:\n    set A = 1\nset B = 7\n# always\nset B = 2\nfor(I := 0..2):\n    set B = B + I")));

	TestTrue(TEXT("The added clause moves to the front"), Subject->MoveBlockClause(2, 0).bOk);
	TestTrue(TEXT("The brace clause moves to the front of the other class"), Braces->MoveBlockClause(2, 0).bOk);

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClauseEdit::Nodes(*Subject);
	const TArray<FString> BodiesBefore = BlockClauseEdit::BodyTexts(*Subject);
	const TArray<FString> BraceBodiesBefore = BlockClauseEdit::BodyTexts(*Braces);
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bcn_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Nested bodies:\n%s"), *Regenerated));
	TestTrue(TEXT("The file has each clause as the model has it, nested lines under their statements and the statement after an if beside it"), BlockClauseEdit::ContainsInOrder(Regenerated, {
		TEXT("block:"), TEXT("if (B > 5):"), TEXT("set B = 0"), TEXT("# after the if"), TEXT("set A = 2"),
		TEXT("Helper<public>():int ="),
		TEXT("block:"), TEXT("if (A > 3):"), TEXT("set A = 3"), TEXT("else:"), TEXT("set A = 4"),
		TEXT("block:"), TEXT("# decide"), TEXT("if (A > 5):"), TEXT("set A = 0"), TEXT("else:"), TEXT("set A = 1"), TEXT("set B = 7"), TEXT("# always"), TEXT("set B = 2"), TEXT("for(I := 0..2):"), TEXT("set B = B + I"),
		TEXT("bcn_braces<public> := class:") }));
	TestTrue(TEXT("The statement after the if is written at the if's column"), Regenerated.Contains(TEXT("\n            set B = 0\n        # after the if\n        set A = 2")));
	TestTrue(TEXT("The comment above an edited clause stays above it"), BlockClauseEdit::ContainsInOrder(Regenerated, { TEXT("# first clause"), TEXT("block:"), TEXT("if (A > 3):") }));
	TestTrue(TEXT("The comment above a clause that changed place goes with it"), BlockClauseEdit::ContainsInOrder(Regenerated, { TEXT("# second clause"), TEXT("block:"), TEXT("# decide") }));

	TArray<FString> Lines;
	Regenerated.ParseIntoArrayLines(Lines);
	TestFalse(TEXT("No two block clauses share a line"), Lines.ContainsByPredicate([](const FString& Line) { return Line.Find(TEXT("block")) != Line.Find(TEXT("block"), ESearchCase::CaseSensitive, ESearchDir::FromEnd); }));

	if (!TestTrue(TEXT("The regenerated files compile"), Scope.RecompileWithTexts(Regenerated, { CopySource })))
	{
		return false;
	}

	TestTrue(TEXT("The same block clause nodes are back after the build, with the same bodies"), BlockClauseEdit::Nodes(*Subject) == NodesBefore && BlockClauseEdit::BodyTexts(*Subject) == BodiesBefore);
	TestEqual(TEXT("The build reads the nested body with its four statements"), StatementNum(*Nested), 4);
	TestEqual(TEXT("The build reads the added body with its two statements"), StatementNum(*Added), 2);
	TestTrue(TEXT("The other class's clauses read back in their new order"), BlockClauseEdit::BodyTexts(*Braces) == BraceBodiesBefore);
	TestEqual(TEXT("The imported class's nested body reads back as it was copied"), Copy->GetBlockClauses()[1]->GetBodyText(), NestedText);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified() || Braces->IsModified() || Copy->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class rename reaches a block clause whose body was set as text or added since the build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseRenameAfterTextEditTest, "System.VerseCodeModel.BlockClause.RenameClassAfterTextEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseRenameAfterTextEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bct_target<public> := class:\n"
		"    Value<public>:int = 3\n"
		"\n"
		"bct_user<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("bct_target"));
	const TSharedPtr<FVerseCodeModelClass> User = Scope.FindSubjectClass(*this, TEXT("bct_user"));
	if (!Target.IsValid() || !User.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A body naming the class is set as text"), User->GetMutableBlockClauses()[0]->SetBodyText(TEXT("set A = bct_target{}.Value + 1")));
	TestTrue(TEXT("A block clause naming the class is added"), User->AddBlockClause(TEXT("set A = bct_target{}.Value + 2")).IsValid());
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bct_renamed"));
	if (!TestEqual(TEXT("The class is renamed"), CodeModel.RenameClass(Target->GetVersePath(), TEXT("bct_renamed")), NewPath))
	{
		return false;
	}

	TestTrue(TEXT("Both bodies spell the new name"), BlockClauseEdit::BodyTexts(*User) == TArray<FString>({ TEXT("setA=bct_renamed{}.Value+1"), TEXT("setA=bct_renamed{}.Value+2") }));
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bct_renamed"), Regenerated))
	{
		return false;
	}

	TestFalse(TEXT("The file spells the old name nowhere"), Regenerated.Contains(TEXT("bct_target")));
	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left modified"), Target->IsModified() || User->IsModified());
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
