// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/FileHelper.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::SourceTextTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Classes in two modules, so a reference is spelled through the module that reaches it. */
const TCHAR* SourceSnippet = TEXT(R"(
	vst_other<public> := module:
	    vst_far<public> := class {}

	vst_subject<public> := class:
	    Count<public>:int = 1

	vst_near<public> := class {}
)");

} // namespace UE::VerseCodeModel::Toolset::SourceTextTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetSourceTextReadsTest, "System.VerseCodeModelToolset.SourceTextReads", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetSourceTextReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::SourceTextTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(SourceSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vst_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject]()
	{
		// The file as the build read it, edits aside.
		UVerseCodeModelTools::SetValue(Subject, TEXT("Count"), TEXT("5"));
		const FString SourceText = UVerseCodeModelTools::GetSourceText(Subject);
		TestTrue(*FString::Printf(TEXT("The source text, as the build read it:\n%s"), *SourceText), RemoveWhitespace(SourceText).Contains(TEXT("vst_subject<public>:=class:Count<public>:int=1")));

		// The compiler's trees of a declaration.
		TestTrue(TEXT("The semantic tree names the class"), UVerseCodeModelTools::PrintAst(Subject).Contains(TEXT("vst_subject")));
		TestFalse(TEXT("The syntax tree is printed"), UVerseCodeModelTools::PrintVst(Subject).IsEmpty());

		// Where the declaration sits: the line of `vst_subject<public> := class:`, the second declaration of the file.
		const FVerseCodeModelTextRangeInfo Range = UVerseCodeModelTools::GetClassDeclarationRange(Subject);
		TArray<FString> Lines;
		SourceText.ParseIntoArray(Lines, TEXT("\n"), false);
		TestTrue(TEXT("The declaration is found"), Range.bIsFound && Range.EndLine >= Range.StartLine);
		TestTrue(TEXT("On the line that declares it"), Lines.IsValidIndex(Range.StartLine) && Lines[Range.StartLine].Contains(TEXT("vst_subject")));
		const FString Added = Scope.Path(TEXT("vst_added"));
		UVerseCodeModelTools::AddClass(Added);
		TestFalse(TEXT("A class no build has seen has none"), UVerseCodeModelTools::GetClassDeclarationRange(Added).bIsFound);

		// Names read from text and spelled for a scope.
		TestEqual(TEXT("The class a text declares"), UVerseCodeModelTools::GetClassNameFromText(TEXT("named_here<public> := class:\n    X:int = 1\n")), FString(TEXT("named_here")));
		TestTrue(TEXT("None for text that declares no class"), UVerseCodeModelTools::GetClassNameFromText(TEXT("X:int = 1")).IsEmpty());
		TestEqual(TEXT("A class of the same module by its name"), UVerseCodeModelTools::SpellReference(Subject, Scope.Path(TEXT("vst_near"))), FString(TEXT("vst_near")));
		const FString Far = UVerseCodeModelTools::SpellReference(Subject, Scope.Path(TEXT("vst_other/vst_far")));
		TestEqual(TEXT("One of another module through that module"), Far, FString(TEXT("vst_other.vst_far")));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString Refusals = CaptureRaisedErrors([&Scope, &Subject]()
	{
		UVerseCodeModelTools::SpellReference(Subject, Scope.Path(TEXT("vst_nowhere")));
		UVerseCodeModelTools::SaveSourceText(Subject, TEXT("vst_subject<public> := class {}"));
	});
	TestTrue(TEXT("A target that names nothing raises"), Refusals.Contains(TEXT("vst_nowhere")));
	TestTrue(TEXT("A snippet held in memory is not written by hand"), Refusals.Contains(TEXT("may not be written by hand")));
	return true;
}

// Writing a class's file of the editor's own program, whose source is on disk.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetSaveSourceTextTest, "System.VerseCodeModelToolset.SaveSourceText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetSaveSourceTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::SourceTextTests;
	using UE::VerseCodeModel::Toolset::Tests::FToolsetEditorTestFile;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetEditorTestFile Host(TEXT("vcm_toolset_source_host"), TEXT("vcm_toolset_source_host<public> := class:\n    Count<public>:int = 1\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_source_host")).ToString();
	const FString NewText = TEXT("vcm_toolset_source_host<public> := class:\n    Count<public>:int = 9\n");
	TestEqual(TEXT("The text is written raising nothing"), CaptureRaisedErrors([&Subject, &NewText]() { UVerseCodeModelTools::SaveSourceText(Subject, NewText); }), FString());

	FString OnDisk;
	if (TestTrue(TEXT("The file is there to read"), FFileHelper::LoadFileToString(OnDisk, *Host.GetFilePath())))
	{
		TestEqual(TEXT("Holding the text written"), RemoveWhitespace(OnDisk), RemoveWhitespace(NewText));
	}
	TestEqual(TEXT("The model is not told until a build"), UVerseCodeModelTools::GetValueText(Subject, TEXT("Count")), FString(TEXT("1")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
