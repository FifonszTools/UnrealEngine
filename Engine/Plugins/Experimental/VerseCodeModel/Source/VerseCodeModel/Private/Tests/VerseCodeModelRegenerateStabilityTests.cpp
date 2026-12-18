// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::RegenerateStability
{
	/** Multi-line function bodies inside class bodies, which is where repeated saves were seen to grow blank lines. */
	static const TCHAR* FixtureText = TEXT(
		"stab_module := module:\n"
		"    stab_root<public> := class:\n"
		"        var Count<public>:int = 1\n"
		"        First<public>():int=\n"
		"            Local := 2\n"
		"            Local + Count\n"
		"        Second<public>():int=\n"
		"            3\n"
		"        Third<public>():void=\n"
		"            set Count = 4\n"
		"\n"
		"    stab_other<public> := class:\n"
		"        Value<public>:int = 1\n"
		"        Only<public>():int=\n"
		"            Value\n");

	/** One line per source line with the line breaks made visible, so a failure report shows where lines were added. */
	static FString Visible(const FString& Text)
	{
		return Text.Replace(TEXT("\r"), TEXT("\\r")).Replace(TEXT("\n"), TEXT("\\n\n"));
	}

	static int32 CountLines(const FString& Text)
	{
		int32 Count = 0;
		for (const TCHAR Char : Text)
		{
			Count += Char == TEXT('\n') ? 1 : 0;
		}
		return Count;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateStableTest, "System.VerseCodeModel.Regenerate.Stable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateStableTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// Regenerating an unedited class reprints its whole file from the compiled tree. Printing may reformat the
	// hand-written fixture once, so the first output is the baseline; from then on the text has to come back
	// unchanged through parse and print, or every save would keep changing the file.
	FString Previous;
	{
		const FVerseCodeModelTestScope Scope(RegenerateStability::FixtureText);
		if (!Scope.ReportCompiled(*this)
			|| !Scope.FindSubjectClass(*this, TEXT("stab_module/stab_root")).IsValid()
			|| !Scope.RegenerateSource(*this, TEXT("stab_module/stab_root"), Previous))
		{
			return false;
		}
	}

	AddInfo(FString::Printf(TEXT("First regeneration (%d lines):\n%s"), RegenerateStability::CountLines(Previous), *RegenerateStability::Visible(Previous)));

	for (int32 Round = 1; Round <= 3; ++Round)
	{
		const FVerseCodeModelTestScope Scope(Previous);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FString Current;
		if (!Scope.FindSubjectClass(*this, TEXT("stab_module/stab_root")).IsValid()
			|| !Scope.RegenerateSource(*this, TEXT("stab_module/stab_root"), Current))
		{
			return false;
		}

		if (Current != Previous)
		{
			AddError(FString::Printf(TEXT("Round %d changed the text: %d lines became %d.\nBefore:\n%s\nAfter:\n%s"),
				Round, RegenerateStability::CountLines(Previous), RegenerateStability::CountLines(Current),
				*RegenerateStability::Visible(Previous), *RegenerateStability::Visible(Current)));

			// The trees the round printed from, with their line-break counts: which node absorbed the extra
			// line is what a fix has to know.
			const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
			AddInfo(FString::Printf(TEXT("Round %d trees:\n%s\n%s"), Round,
				*CodeModel.Debug().PrintVst(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("stab_module/stab_root"))),
				*CodeModel.Debug().PrintVst(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("stab_module/stab_other")))));
		}

		Previous = Current;
	}

	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
