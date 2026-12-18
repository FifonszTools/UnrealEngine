// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Tests/VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "Write/VerseCodeModelWrite.h"

namespace VerseCodeModelSpliceDiffTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** Bodies spelled as no printer spells them, with comments the model does not hold. */
const FString Fixture =
	TEXT("sd_rig<public> := class<concrete>:\n")
	TEXT("    Count<public>:int = 1\n")
	TEXT("\n")
	TEXT("    Add<public>(X:int):void = {}\n")
	TEXT("\n")
	TEXT("    Build<public>():void =\n")
	TEXT("        A:int=1+2   # first\n")
	TEXT("        Add( A )\n")
	TEXT("        # about B\n")
	TEXT("        B:int=A*3   # as typed\n")
	TEXT("        if (B>2):\n")
	TEXT("            Add( B )   # inner\n")
	TEXT("        Add(  Count  )\n")
	TEXT("\n")
	TEXT("    Twice<public>(X:int):int =\n")
	TEXT("        Y:int=X+X   # sum\n")
	TEXT("        Y*2\n");

const FString LetFixture =
	TEXT("sd_vec<public> := class<concrete>:\n")
	TEXT("    Forward<public>:float = 0.0\n")
	TEXT("    Up<public>:float = 0.0\n")
	TEXT("\n")
	TEXT("sd_rig<public> := class<concrete>:\n")
	TEXT("    Make<public>():sd_vec =\n")
	TEXT("        sd_vec:\n")
	TEXT("            let:\n")
	TEXT("                P:float=1.0   # one\n")
	TEXT("                Q:float=2.0\n")
	TEXT("            Forward := P\n")
	TEXT("            Up  :=  Q   # up\n");

struct FCase
{
	const TCHAR* What;

	TFunction<bool(FVerseCodeModelClass&)> Edit;

	/** What the file is expected to differ from its fixture by: each first text replaced by the second. */
	TArray<TPair<FString, FString>> Changes;
};

TSharedPtr<FVerseCodeModelBlockExpr> BodyOf(FVerseCodeModelClass& Rig, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = Rig.GetMutableFunction(FunctionName).Pin();
	return Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
}

TSharedPtr<FVerseCodeModelExpr> ParseIn(FVerseCodeModelClass& Rig, const TCHAR* FunctionName, const TCHAR* Text)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = Rig.GetMutableFunction(FunctionName).Pin();
	return Function.IsValid() ? Function->ParseExpr(Text) : nullptr;
}

/** Runs each case on a build of InFixture of its own: the edit, then the file regenerated, compared whole. */
void RunCases(FAutomationTestBase& Test, const FString& InFixture, const TArray<FCase>& Cases, bool bCompiles)
{
	using UE::VerseCodeModel::FWriter;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);
	for (const FCase& Case : Cases)
	{
		const FTestScope Scope(InFixture);
		if (!Scope.ReportCompiled(Test))
		{
			return;
		}

		const TSharedPtr<FVerseCodeModelClass> Rig = Scope.FindSubjectClass(Test, TEXT("sd_rig"));
		const int32 PrintedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
		const int32 WholeFileNumBefore = FWriter::GetRegenerateStats().WholeFileNum;
		FString Regenerated;
		if (!Rig.IsValid()
			|| !Test.TestTrue(FString::Printf(TEXT("%s: the edit is taken"), Case.What), Case.Edit(*Rig))
			|| !Scope.RegenerateSource(Test, TEXT("sd_rig"), Regenerated))
		{
			continue;
		}

		FString Expected = InFixture;
		for (const TPair<FString, FString>& Change : Case.Changes)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: the fixture has '%s'"), Case.What, *Change.Key), Expected.Contains(Change.Key, ESearchCase::CaseSensitive));
			Expected.ReplaceInline(*Change.Key, *Change.Value, ESearchCase::CaseSensitive);
		}

		Test.TestEqual(FString::Printf(TEXT("%s: the file differs by that alone"), Case.What), Regenerated, Expected);
		Test.TestEqual(FString::Printf(TEXT("%s: no function was printed whole"), Case.What), FWriter::GetRegenerateStats().FunctionPrintedNum, PrintedNumBefore);
		Test.TestEqual(FString::Printf(TEXT("%s: the file was not printed whole"), Case.What), FWriter::GetRegenerateStats().WholeFileNum, WholeFileNumBefore);
		if (bCompiles)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: the file compiles as written"), Case.What), Scope.RecompileWithTexts(Regenerated));
		}
	}
}
} // namespace VerseCodeModelSpliceDiffTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSpliceDiffStatementsTest, "System.VerseCodeModel.Regenerate.SpliceDiff.Statements", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSpliceDiffStatementsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSpliceDiffTestsPrivate;

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a statement is added between two"),
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = BodyOf(Rig, TEXT("Build"));
			const TSharedPtr<FVerseCodeModelExpr> Statement = ParseIn(Rig, TEXT("Build"), TEXT("Add(7)"));
			return Body.IsValid() && Statement.IsValid() && Body->InsertStatements(1, { Statement.ToSharedRef() });
		},
		{ { TEXT("        Add( A )\n"), TEXT("        Add(7)\n        Add( A )\n") } } });

	Cases.Add({ TEXT("a statement is added after the last"),
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = BodyOf(Rig, TEXT("Build"));
			const TSharedPtr<FVerseCodeModelExpr> Statement = ParseIn(Rig, TEXT("Build"), TEXT("Add(8)"));
			return Body.IsValid() && Statement.IsValid() && Body->InsertStatements(5, { Statement.ToSharedRef() });
		},
		{ { TEXT("        Add(  Count  )\n"), TEXT("        Add(  Count  )\n        Add(8)\n") } } });

	Cases.Add({ TEXT("a statement is removed"),
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = BodyOf(Rig, TEXT("Build"));
			return Body.IsValid() && Body->RemoveStatement(1).IsValid();
		},
		{ { TEXT("        Add( A )\n"), TEXT("") } } });

	Cases.Add({ TEXT("a statement is removed and another changed"),
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = BodyOf(Rig, TEXT("Build"));
			const TSharedPtr<FVerseCodeModelExpr> Statement = ParseIn(Rig, TEXT("Build"), TEXT("A:int = 1 + 9"));
			return Body.IsValid() && Statement.IsValid() && Body->RemoveStatement(1).IsValid() && Body->ReplaceStatement(0, Statement.ToSharedRef()).IsValid();
		},
		{ { TEXT("        Add( A )\n"), TEXT("") }, { TEXT("A:int=1+2"), TEXT("A:int=1+9") } } });

	RunCases(*this, Fixture, Cases, /*bCompiles*/ true);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSpliceDiffRenamesTest, "System.VerseCodeModel.Regenerate.SpliceDiff.Renames", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSpliceDiffRenamesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSpliceDiffTestsPrivate;

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a parameter is renamed where it is declared and where the body names it"),
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = Rig.GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->RenameParameter(0, TEXT("Value"));
		},
		{ { TEXT("Twice<public>(X:int):int =\n        Y:int=X+X   # sum"), TEXT("Twice<public>(Value:int):int =\n        Y:int=Value+Value   # sum") } } });

	Cases.Add({ TEXT("a field a body names is renamed"),
		[](FVerseCodeModelClass& Rig) { return Rig.RenameField(TEXT("Count"), TEXT("Total")).bOk; },
		{ { TEXT("Count<public>:int = 1"), TEXT("Total<public>:int = 1") }, { TEXT("Add(  Count  )"), TEXT("Add(  Total  )") } } });

	Cases.Add({ TEXT("a field a body names is renamed and that body edited"),
		[](FVerseCodeModelClass& Rig)
		{
			if (!Rig.RenameField(TEXT("Count"), TEXT("Total")).bOk)
			{
				return false;
			}
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = BodyOf(Rig, TEXT("Build"));
			const TSharedPtr<FVerseCodeModelExpr> Statement = ParseIn(Rig, TEXT("Build"), TEXT("A:int = 1 + 9"));
			return Body.IsValid() && Statement.IsValid() && Body->ReplaceStatement(0, Statement.ToSharedRef()).IsValid();
		},
		{ { TEXT("Count<public>:int = 1"), TEXT("Total<public>:int = 1") }, { TEXT("Add(  Count  )"), TEXT("Add(  Total  )") }, { TEXT("A:int=1+2"), TEXT("A:int=1+9") } } });

	RunCases(*this, Fixture, Cases, /*bCompiles*/ true);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSpliceDiffLetTest, "System.VerseCodeModel.Regenerate.SpliceDiff.LetBlock", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSpliceDiffLetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSpliceDiffTestsPrivate;

	// TODO: model an archetype's let and block clauses, then edit its arguments here and expect a splice that keeps the clause.
	const FTestScope Scope(LetFixture);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Rig = Scope.FindSubjectClass(*this, TEXT("sd_rig"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Rig.IsValid() ? BodyOf(*Rig, TEXT("Make")) : nullptr;
	if (!TestTrue(TEXT("Make has a body"), Body.IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelExpr> Statement = Body->GetMutableStatement(0).Pin();
	TestTrue(TEXT("An archetype that holds a let block reads as opaque, so no argument edit can drop the block"), CastNode<FVerseCodeModelOpaqueExpr>(Statement).IsValid());
	TestFalse(TEXT("It does not read as an archetype"), CastNode<FVerseCodeModelArchetypeExpr>(Statement).IsValid());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSpliceDiffFallbackTest, "System.VerseCodeModel.Regenerate.SpliceDiff.FallbackPerFunction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSpliceDiffFallbackTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSpliceDiffTestsPrivate;
	using UE::VerseCodeModel::FWriter;

	// Poke's call has an empty argument list in parentheses, which no argument can be added to by a difference.
	const FString FallbackFixture =
		TEXT("sd_rig<public> := class<concrete>:\n")
		TEXT("    Bump<public>(?By:int = 1):void = {}\n")
		TEXT("\n")
		TEXT("    Poke<public>():void =\n")
		TEXT("        Bump( )   # default\n")
		TEXT("\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        Y:int=X+X   # sum\n")
		TEXT("        Y*2\n");

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);
	const FTestScope Scope(FallbackFixture);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Rig = Scope.FindSubjectClass(*this, TEXT("sd_rig"));
	if (!Rig.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelBlockExpr> Poke = BodyOf(*Rig, TEXT("Poke"));
	const TSharedPtr<FVerseCodeModelExpr> Call = ParseIn(*Rig, TEXT("Poke"), TEXT("Bump(?By := 2)"));
	const TSharedPtr<FVerseCodeModelBlockExpr> Twice = BodyOf(*Rig, TEXT("Twice"));
	const TSharedPtr<FVerseCodeModelExpr> Sum = ParseIn(*Rig, TEXT("Twice"), TEXT("Y:int = X + 9"));
	if (!TestTrue(TEXT("The call is given an argument"), Poke.IsValid() && Call.IsValid() && Poke->ReplaceStatement(0, Call.ToSharedRef()).IsValid())
		|| !TestTrue(TEXT("The sum is changed"), Twice.IsValid() && Sum.IsValid() && Twice->ReplaceStatement(0, Sum.ToSharedRef()).IsValid()))
	{
		return false;
	}

	const int32 PrintedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
	const int32 WholeFileNumBefore = FWriter::GetRegenerateStats().WholeFileNum;
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("sd_rig"), Regenerated))
	{
		return false;
	}

	FString Expected = FallbackFixture;
	Expected.ReplaceInline(TEXT("Y:int=X+X"), TEXT("Y:int=X+9"), ESearchCase::CaseSensitive);
	Expected.ReplaceInline(TEXT("        Bump( )   # default\n"), TEXT("        Bump(?By := 2)\n"), ESearchCase::CaseSensitive);
	TestEqual(TEXT("The function whose difference cannot be written is printed whole, the other keeps its spelling"), Regenerated, Expected);
	TestEqual(TEXT("One function was printed whole"), FWriter::GetRegenerateStats().FunctionPrintedNum, PrintedNumBefore + 1);
	TestEqual(TEXT("The file was not printed whole"), FWriter::GetRegenerateStats().WholeFileNum, WholeFileNumBefore);
	TestTrue(TEXT("The file compiles as written"), Scope.RecompileWithTexts(Regenerated));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSpliceDiffSwitchedOffTest, "System.VerseCodeModel.Regenerate.SpliceDiff.SwitchedOff", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSpliceDiffSwitchedOffTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSpliceDiffTestsPrivate;
	using UE::VerseCodeModel::FWriter;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing SplicingWithoutDifferences(1);
	const FTestScope Scope(Fixture);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Rig = Scope.FindSubjectClass(*this, TEXT("sd_rig"));
	if (!Rig.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelBlockExpr> Twice = BodyOf(*Rig, TEXT("Twice"));
	const TSharedPtr<FVerseCodeModelExpr> Sum = ParseIn(*Rig, TEXT("Twice"), TEXT("Y:int = X + 9"));
	if (!TestTrue(TEXT("The sum is changed"), Twice.IsValid() && Sum.IsValid() && Twice->ReplaceStatement(0, Sum.ToSharedRef()).IsValid()))
	{
		return false;
	}

	const int32 PrintedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
	const int32 WholeFileNumBefore = FWriter::GetRegenerateStats().WholeFileNum;
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("sd_rig"), Regenerated))
	{
		return false;
	}

	const int32 TwiceAt = Fixture.Find(TEXT("    Twice<public>"), ESearchCase::CaseSensitive);
	TestTrue(TEXT("The text before the edited function is kept as it is"), Regenerated.StartsWith(Fixture.Left(TwiceAt), ESearchCase::CaseSensitive));
	TestFalse(TEXT("The edited function is not written by its differences"), Regenerated.Contains(TEXT("Y:int=X+9"), ESearchCase::CaseSensitive));
	TestEqual(TEXT("One function was printed whole"), FWriter::GetRegenerateStats().FunctionPrintedNum, PrintedNumBefore + 1);
	TestEqual(TEXT("The file was not printed whole"), FWriter::GetRegenerateStats().WholeFileNum, WholeFileNumBefore);
	TestTrue(TEXT("The file compiles as written"), Scope.RecompileWithTexts(Regenerated));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
