// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Tests/VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "Write/VerseCodeModelWrite.h"

namespace VerseCodeModelSameShapeReplacementTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** A rig whose Build gives AddModifier an archetype holding another, laid out over lines of its own with a space left after a comma. */
const FString Fixture =
	TEXT("ss_vec<public> := class<concrete>:\n")
	TEXT("    Forward<public>:float = 0.0\n")
	TEXT("    Up<public>:float = 0.0\n")
	TEXT("    Right<public>:float = 0.0\n")
	TEXT("\n")
	TEXT("ss_vec_sub<public> := class<concrete>(ss_vec):\n")
	TEXT("    Extra<public>:float = 0.0\n")
	TEXT("\n")
	TEXT("ss_modifier<public> := class<concrete>:\n")
	TEXT("    Translation<public>:ss_vec = ss_vec{}\n")
	TEXT("\n")
	TEXT("ss_rig<public> := class<concrete>:\n")
	TEXT("    AddModifier<public>(Modifier:ss_modifier):void = {}\n")
	TEXT("\n")
	TEXT("    Build<public>():void =\n")
	TEXT("        A:int=1+2\n")
	TEXT("        AddModifier(\n")
	TEXT("            ss_modifier {\n")
	TEXT("                Translation := ss_vec {\n")
	TEXT("                    Forward := -384.0, \n")
	TEXT("                    Up := 190.0\n")
	TEXT("                }\n")
	TEXT("            })\n")
	TEXT("        B:int=A*3   # as typed\n");

/** The value of Translation as Fixture spells it. */
const FString FixtureVec =
	TEXT("ss_vec {\n")
	TEXT("                    Forward := -384.0, \n")
	TEXT("                    Up := 190.0\n")
	TEXT("                }");

/** What an edit works on: Build, its body, the call of its second statement and the archetype that call is given. */
struct FSubject
{
	explicit FSubject(const FTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelClass> Rig = Scope.GetCodeModel().FindClass(FTestScope::MakeTestVersePath(TEXT("ss_rig"))).Pin();
		Build = Rig.IsValid() ? Rig->GetMutableFunction(TEXT("Build")).Pin() : nullptr;
		Body = Build.IsValid() ? Build->GetMutableBody().Pin() : nullptr;
		Call = Body.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Body->GetMutableStatement(1).Pin()) : nullptr;
		Modifier = Call.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Call->GetMutableArgument(0).Pin()) : nullptr;
	}

	bool IsValid() const
	{
		return Modifier.IsValid();
	}

	/** Puts the value Text spells in the place of Translation's, as a panel does: the member's whole text parsed. */
	bool SetTranslation(const TCHAR* Text) const
	{
		const TSharedPtr<FVerseCodeModelExpr> Value = Build->ParseExpr(Text);
		return Value.IsValid() && Modifier->SetArgument(TEXT("Translation"), Value.ToSharedRef());
	}

	bool ReplaceStatement(int32 Index, const TCHAR* Text) const
	{
		const TSharedPtr<FVerseCodeModelExpr> Statement = Build->ParseExpr(Text);
		return Statement.IsValid() && Body->ReplaceStatement(Index, Statement.ToSharedRef()).IsValid();
	}

	TSharedPtr<FVerseCodeModelFunction> Build;
	TSharedPtr<FVerseCodeModelBlockExpr> Body;
	TSharedPtr<FVerseCodeModelInvocationExpr> Call;
	TSharedPtr<FVerseCodeModelArchetypeExpr> Modifier;
};

struct FCase
{
	const TCHAR* What;

	TFunction<bool(const FSubject&)> Edit;

	/** What the file is expected to differ from Fixture by: each first text replaced by the second. */
	TArray<TPair<FString, FString>> Changes;
};

/** Runs each case on a build of Fixture of its own: the edit, then the file regenerated, compared whole and compiled. */
void RunCases(FAutomationTestBase& Test, const TArray<FCase>& Cases)
{
	using UE::VerseCodeModel::FWriter;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);
	for (const FCase& Case : Cases)
	{
		const FTestScope Scope(Fixture);
		if (!Scope.ReportCompiled(Test))
		{
			return;
		}

		const FSubject Subject(Scope);
		const int32 DroppedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
		FString Regenerated;
		if (!Test.TestTrue(FString::Printf(TEXT("%s: the body is read"), Case.What), Subject.IsValid())
			|| !Test.TestTrue(FString::Printf(TEXT("%s: the edit is taken"), Case.What), Case.Edit(Subject))
			|| !Scope.RegenerateSource(Test, TEXT("ss_rig"), Regenerated))
		{
			continue;
		}

		FString Expected = Fixture;
		for (const TPair<FString, FString>& Change : Case.Changes)
		{
			Test.TestTrue(FString::Printf(TEXT("%s: the fixture has '%s'"), Case.What, *Change.Key), Expected.Contains(Change.Key, ESearchCase::CaseSensitive));
			Expected.ReplaceInline(*Change.Key, *Change.Value, ESearchCase::CaseSensitive);
		}

		Test.TestEqual(FString::Printf(TEXT("%s: the file differs by that alone"), Case.What), Regenerated, Expected);
		Test.TestEqual(FString::Printf(TEXT("%s: the function was not printed whole"), Case.What), FWriter::GetRegenerateStats().FunctionPrintedNum, DroppedNumBefore);
		Test.TestTrue(FString::Printf(TEXT("%s: the file compiles as written"), Case.What), Scope.RecompileWithTexts(Regenerated));
	}
}

} // namespace VerseCodeModelSameShapeReplacementTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSameShapeReplacementKeepsSpellingTest, "System.VerseCodeModel.Regenerate.SameShapeReplacement.KeepsSpelling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSameShapeReplacementKeepsSpellingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSameShapeReplacementTestsPrivate;

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a member's value is replaced by one that differs by a number"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 200.0}")); },
		{ { TEXT("190.0"), TEXT("200.0") } } });

	Cases.Add({ TEXT("the value is replaced twice, the second time in the place of a node made in memory"),
		[](const FSubject& Subject)
		{
			return Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 200.0}")) && Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 210.0}"));
		},
		{ { TEXT("190.0"), TEXT("210.0") } } });

	Cases.Add({ TEXT("the value is replaced and then replaced by what the source had"),
		[](const FSubject& Subject)
		{
			return Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 200.0}")) && Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 190.0}"));
		},
		{} });

	Cases.Add({ TEXT("the value is replaced by one that differs by both numbers"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec{Forward := -100.0, Up := 200.0}")); },
		{ { TEXT("-384.0"), TEXT("-100.0") }, { TEXT("190.0"), TEXT("200.0") } } });

	Cases.Add({ TEXT("the call's argument is replaced by one that differs by a number two archetypes down"),
		[](const FSubject& Subject)
		{
			const TSharedPtr<FVerseCodeModelExpr> Argument = Subject.Build->ParseExpr(TEXT("ss_modifier{Translation := ss_vec{Forward := -384.0, Up := 200.0}}"));
			return Argument.IsValid() && Subject.Call->SetArgument(0, Argument.ToSharedRef());
		},
		{ { TEXT("190.0"), TEXT("200.0") } } });

	Cases.Add({ TEXT("a statement is replaced by one that differs by a number"),
		[](const FSubject& Subject) { return Subject.ReplaceStatement(0, TEXT("A:int = 1 + 5")); },
		{ { TEXT("A:int=1+2"), TEXT("A:int=1+5") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSameShapeReplacementOtherShapeTest, "System.VerseCodeModel.Regenerate.SameShapeReplacement.OtherShapeIsPrinted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSameShapeReplacementOtherShapeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSameShapeReplacementTestsPrivate;

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a value with a member more gains it after those it has, laid out as they are"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec{Forward := -384.0, Up := 200.0, Right := 1.0}")); },
		{ { FixtureVec, TEXT("ss_vec {\n                    Forward := -384.0, \n                    Up := 200.0,\n                    Right := 1.0\n                }") } } });

	Cases.Add({ TEXT("a value of another type differs by the type's name and the number"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec_sub{Forward := -384.0, Up := 200.0}")); },
		{ { FixtureVec, TEXT("ss_vec_sub {\n                    Forward := -384.0, \n                    Up := 200.0\n                }") } } });

	Cases.Add({ TEXT("a value with its members in another order has them moved, on the lines they had"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec{Up := 190.0, Forward := -384.0}")); },
		{ { FixtureVec, TEXT("ss_vec {\n                    Up := 190.0,\n                    Forward := -384.0\n                }") } } });

	Cases.Add({ TEXT("a value with no member loses the lines of those it had"),
		[](const FSubject& Subject) { return Subject.SetTranslation(TEXT("ss_vec_sub{}")); },
		{ { FixtureVec, TEXT("ss_vec_sub {\n                }") } } });

	Cases.Add({ TEXT("a statement with another operator differs by the operator"),
		[](const FSubject& Subject) { return Subject.ReplaceStatement(0, TEXT("A:int = 1 - 2")); },
		{ { TEXT("A:int=1+2"), TEXT("A:int=1-2") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSignedLiteralKeepsItsSignTest, "System.VerseCodeModel.Regenerate.SignedLiteralKeepsItsSign", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSignedLiteralKeepsItsSignTest::RunTest(const FString& Parameters)
{
	using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// A negative number alone, and one an operation goes on from: the compiled program holds each as one number.
	const FString Snippet =
		TEXT("sl_vec<public> := class<concrete>:\n")
		TEXT("    Forward<public>:float = 0.0\n")
		TEXT("    Up<public>:float = 0.0\n")
		TEXT("    Right<public>:float = 0.0\n")
		TEXT("\n")
		TEXT("sl_host<public> := class<concrete>:\n")
		TEXT("    Take<public>(Vec:sl_vec):void = {}\n")
		TEXT("\n")
		TEXT("    Build<public>():void =\n")
		TEXT("        Take(sl_vec{Forward := -384.0, Up := 190.0, Right := -2.0 + 0.5})\n");

	for (const bool bSplices : { false, true })
	{
		const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(bSplices);
		const FTestScope Scope(Snippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		// A sibling of the negative numbers changes, so the archetype holding them is written from its nodes.
		const TSharedPtr<FVerseCodeModelClass> Host = Scope.FindSubjectClass(*this, TEXT("sl_host"));
		const TSharedPtr<FVerseCodeModelFunction> Build = Host.IsValid() ? Host->GetMutableFunction(TEXT("Build")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelBlockExpr> Body = Build.IsValid() ? Build->GetMutableBody().Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelInvocationExpr> Call = Body.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Body->GetMutableStatement(0).Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelArchetypeExpr> Vec = Call.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Call->GetMutableArgument(0).Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelLiteralExpr> Up = Vec.IsValid() ? CastNode<FVerseCodeModelLiteralExpr>(Vec->FindMutableArgument(TEXT("Up")).Pin()) : nullptr;
		FString Regenerated;
		if (!TestTrue(TEXT("The number is changed"), Up.IsValid() && Up->SetValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(200.0)))
			|| !Scope.RegenerateSource(*this, TEXT("sl_host"), Regenerated))
		{
			return false;
		}

		const TCHAR* How = bSplices ? TEXT("Spliced") : TEXT("Printed");
		TestTrue(*FString::Printf(TEXT("%s: the numbers beside it keep their signs (%s)"), How, *Regenerated),
			UE::VerseCodeModel::Tests::StripWhitespace(Regenerated).Contains(TEXT("Take(sl_vec{Forward:=-384.0,Up:=200.0,Right:=-2.0+0.5})"), ESearchCase::CaseSensitive));
		if (bSplices)
		{
			TestEqual(TEXT("Spliced: only the number changed"), Regenerated, Snippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));
		}
		TestTrue(*FString::Printf(TEXT("%s: the file compiles as written"), How), Scope.RecompileWithTexts(Regenerated));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
