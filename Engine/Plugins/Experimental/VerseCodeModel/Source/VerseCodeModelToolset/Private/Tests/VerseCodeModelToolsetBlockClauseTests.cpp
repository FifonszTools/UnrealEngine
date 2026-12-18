// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBlockClauseStateTest, "System.VerseCodeModelToolset.BlockClauseState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBlockClauseStateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::TestUtilities;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(TEXT(R"(
		vbc_subject<public> := class:
		    var Count<public>:int = 0
		    block:
		        set Count = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vbc_subject"));
	const auto IsModified = [&Subject](int32 Index)
	{
		const TArray<FVerseCodeModelBlockClauseInfo> BlockClauses = UVerseCodeModelTools::GetBlockClauses(Subject);
		return BlockClauses.IsValidIndex(Index) && BlockClauses[Index].bIsModified;
	};

	const FString Errors = CaptureRaisedErrors([this, &Subject, &IsModified]()
	{
		TestEqual(TEXT("One block clause"), UVerseCodeModelTools::GetBlockClauses(Subject).Num(), 1);
		TestFalse(TEXT("As built, it is not modified"), IsModified(0));
		UVerseCodeModelTools::SetBlockClauseBody(Subject, 0, TEXT("set Count = 2"));
		TestTrue(TEXT("Given another body, it is"), IsModified(0));
		UVerseCodeModelTools::AddBlockClause(Subject, TEXT("set Count = 3"));
		TestTrue(TEXT("One added this session is"), IsModified(1));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vbc_subject"), Source))
	{
		TestFalse(TEXT("After a build of what a save wrote, nothing is left modified"), IsModified(0) || IsModified(1));
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS