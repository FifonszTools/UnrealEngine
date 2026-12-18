// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Misc/Paths.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// -----------------------------------------------------------------------------------------------------
// Where a class is declared in its file: the second class of a snippet sits two lines under the first, on the
// column it is written at; a class added in the model has no declaration to find.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceDeclarationRangeTest, "System.VerseCodeModel.Source.DeclarationRange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceDeclarationRangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("range_first<public> := class {}\n\nrange_second<public> := class(range_first):\n    Count<public>:int = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath FirstPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("range_first"));
	const UE::Core::FVersePath SecondPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("range_second"));

	FVerseCodeModelTextRange First;
	FVerseCodeModelTextRange Second;
	if (!TestTrue(TEXT("The first class has a range"), CodeModel.Source().FindClassDeclarationRange(FirstPath, First))
		|| !TestTrue(TEXT("The second class has a range"), CodeModel.Source().FindClassDeclarationRange(SecondPath, Second)))
	{
		return false;
	}

	TestEqual(TEXT("The second class starts two lines under the first"), Second.StartLine, First.StartLine + 2);
	// The span is the class expression's, so it starts after `name<public> := `, one column further for the longer name.
	TestEqual(TEXT("The second class expression starts one column further than the first"), Second.StartColumn, First.StartColumn + 1);
	TestTrue(TEXT("The first class expression starts after its name"), First.StartColumn > FString(TEXT("range_first<public> := ")).Len() - 1);
	TestTrue(TEXT("The second class spans its body line"), Second.EndLine > Second.StartLine);

	FString SourceText = CodeModel.Source().GetSourceText(SecondPath);
	TArray<FString> Lines;
	SourceText.ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
	TestTrue(TEXT("The range's first line is the declaration line of the source text"),
		Lines.IsValidIndex(Second.StartLine) && Lines[Second.StartLine].Contains(TEXT("range_second")));

	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("range_added"));
	TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid());
	FVerseCodeModelTextRange Added;
	TestFalse(TEXT("An added class has no declaration range"), CodeModel.Source().FindClassDeclarationRange(AddedPath, Added));

	FVerseCodeModelTextRange Unknown;
	TestFalse(TEXT("An unknown path has none"), CodeModel.Source().FindClassDeclarationRange(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("range_nowhere")), Unknown));

	return true;
}

// The file a class is declared in: the program's for a built class, renamed or not; the one a save will write for an added one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceClassFilePathTest, "System.VerseCodeModel.Source.ClassSourceFilePath", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceClassFilePathTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("sf_first<public> := class {}\n"), { TEXT("sf_second<public> := class {}\n") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath FirstPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sf_first"));
	const UE::Core::FVersePath SecondPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sf_second"));

	// Asked before the class is held: the program answers, nothing is extracted for it.
	const FString FirstFile = CodeModel.Source().GetClassSourceFilePath(FirstPath);
	const FString SecondFile = CodeModel.Source().GetClassSourceFilePath(SecondPath);
	TestTrue(*FString::Printf(TEXT("The first class's file: %s"), *FirstFile), FirstFile.EndsWith(TEXT("vcm_test_snippet.verse")));
	TestTrue(*FString::Printf(TEXT("The second class's file: %s"), *SecondFile), SecondFile.EndsWith(TEXT("vcm_test_snippet_1.verse")));
	TestFalse(TEXT("Asking extracted nothing"), CodeModel.Held().FindClass(FirstPath).IsValid());

	const UE::Core::FVersePath Renamed = CodeModel.RenameClass(FirstPath, TEXT("sf_renamed"));
	if (TestTrue(TEXT("Renamed"), Renamed.IsValid()))
	{
		TestEqual(TEXT("A renamed class is still declared in its file"), CodeModel.Source().GetClassSourceFilePath(Renamed), FirstFile);
	}

	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sf_added"));
	if (TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		const FString AddedFile = CodeModel.Source().GetClassSourceFilePath(AddedPath);
		TestTrue(*FString::Printf(TEXT("It is written into a file of its own name, in its module's folder: %s"), *AddedFile),
			FPaths::GetCleanFilename(AddedFile) == TEXT("sf_added.verse") && FPaths::GetPath(AddedFile) == FPaths::GetPath(SecondFile));
	}

	TestTrue(TEXT("A path that names no class has no file"), CodeModel.Source().GetClassSourceFilePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("sf_missing"))).IsEmpty());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
