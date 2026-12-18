// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSharedFileRegenerateTest, "System.VerseCodeModel.SharedFile.RegenerateCarriesSiblings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSharedFileRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"sf_first<public> := class:\n"
		"    Count<public>:int = 1\n"
		"sf_second<public> := class:\n"
		"    Label<public>:string = \"x\"\n");

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> First = Scope.FindSubjectClass(*this, TEXT("sf_first"));
		const TSharedPtr<FVerseCodeModelClass> Second = Scope.FindSubjectClass(*this, TEXT("sf_second"));
		if (!First.IsValid() || !Second.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("First edited"), First->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).IsValid());
		TestTrue(TEXT("Second edited"), Second->AddField(TEXT("Other"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());

		// Regenerated for the first class alone: the second's edit is in the same file, so it has to come along.
		if (!Scope.RegenerateSource(*this, TEXT("sf_first"), GeneratedText))
		{
			return false;
		}
	}

	TestTrue(TEXT("The first class's edit is written"), GeneratedText.Contains(TEXT("Added<public>:int = 2")));
	TestTrue(TEXT("The second class's edit is written with it"), GeneratedText.Contains(TEXT("Other<public>:int = 3")));

	const FVerseCodeModelTestScope Reparsed(GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Second = Reparsed.FindSubjectClass(*this, TEXT("sf_second"));
	if (Second.IsValid())
	{
		TestTrue(TEXT("The second class has its field"), Second->GetField(TEXT("Other")).IsValid());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
