// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/FileHelper.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

namespace UE::VerseCodeModel::Toolset::BuildTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

const TCHAR* BuildSnippetPath = TEXT("vcm_toolset_build.verse");

const TCHAR* BuildModulePath = TEXT("/vcm_toolset_build_tests");

const TCHAR* BuildSnippet = TEXT(R"(
vb_subject<public> := class:
    Count<public>:int = 1

vb_other<public> := class:
    Label<public>:string = "a"
)");

/** The snippet with a declaration that does not type-check: the build fails, and still declares the classes. */
const TCHAR* BrokenSnippet = TEXT(R"(
vb_subject<public> := class:
    Count<public>:int = 1

vb_other<public> := class:
    Label<public>:string = "a"

vb_broken := class:
    Value:int = "not an int"
)");

FString MakePath(const TCHAR* RelativePath)
{
	return FString::Printf(TEXT("%s/%s"), BuildModulePath, RelativePath);
}

} // namespace UE::VerseCodeModel::Toolset::BuildTests

// A code model over a compiler the test drives, which the tools report the builds of.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBuildInfoTest, "System.VerseCodeModelToolset.BuildInfo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBuildInfoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::BuildTests;

	IgnoreCapturedScriptErrors(*this);

	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets;
	Inputs.VersePath = BuildModulePath;
	Inputs.Snippets.Add({ BuildSnippetPath, BuildSnippet });
	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
	const TSharedPtr<IVerseCodeModelProgram> First = Compiler->Compile();
	if (!TestTrue(TEXT("The snippet compiles"), First.IsValid() && First->Succeeded()))
	{
		return false;
	}

	FVerseCodeModel CodeModel(Compiler);
	const FScopedVerseCodeModelToolsTarget ToolsTarget(FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get()), Compiler);

	const FString Subject = MakePath(TEXT("vb_subject"));
	const FString Other = MakePath(TEXT("vb_other"));
	const FString Added = MakePath(TEXT("vb_added"));

	FVerseCodeModelBuildInfo Built;
	const FString Errors = CaptureRaisedErrors([this, &Built, &Subject, &Other, &Added]()
	{
		Built = UVerseCodeModelTools::GetBuildInfo();
		TestTrue(TEXT("After a build that succeeded, the model is available"), Built.State == EVerseCodeModelBuildState::Available);
		TestTrue(TEXT("The last build is there to report on, and succeeded"), Built.bHasProgram && Built.bSucceeded);
		TestFalse(TEXT("With no error"), Built.Diagnostics.ContainsByPredicate([](const FVerseCodeModelDiagnosticInfo& Diagnostic) { return Diagnostic.bIsError; }));

		// The program's view, and the model's.
		TestTrue(TEXT("The last build declares the class"), UVerseCodeModelTools::ProgramHasVersePath(Subject));
		UVerseCodeModelTools::AddClass(Added);
		TestTrue(TEXT("An added class is in the model's view"), UVerseCodeModelTools::GetVersePathKind(Added) == EVersePathKind::Class);
		TestFalse(TEXT("And not in the program's"), UVerseCodeModelTools::ProgramHasVersePath(Added));
		TestFalse(TEXT("Nor is a path nothing declares"), UVerseCodeModelTools::ProgramHasVersePath(MakePath(TEXT("vb_nowhere"))));

		// Held classes: what a tool read, added or edited, and nothing else.
		TestTrue(TEXT("A class nobody read is not held"), UVerseCodeModelTools::GetHeldClassInfo(Other).VersePath.IsEmpty());
		TestEqual(TEXT("An added class is"), UVerseCodeModelTools::GetHeldClassInfo(Added).VersePath, Added);
		UVerseCodeModelTools::SetValue(Subject, TEXT("Count"), TEXT("5"));
		const FVerseCodeModelClassInfo Held = UVerseCodeModelTools::GetHeldClassInfo(Subject);
		TestTrue(TEXT("A class a tool edited is held, with its edits"), Held.VersePath == Subject && Held.bIsModified);

		// Discarding every edit: the value put back, the added class forgotten.
		UVerseCodeModelTools::DiscardEdits();
		TestEqual(TEXT("The value is as the build compiled it"), UVerseCodeModelTools::GetValueText(Subject, TEXT("Count")), FString(TEXT("1")));
		TestFalse(TEXT("The class has no edit left"), UVerseCodeModelTools::GetClassInfo(Subject).bIsModified);
		TestTrue(TEXT("The added class is gone"), UVerseCodeModelTools::GetVersePathKind(Added) == EVersePathKind::Unknown);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	// A build that fails.
	if (!TestTrue(TEXT("The broken text is saved"), Compiler->SaveSourceText(BuildSnippetPath, BrokenSnippet)))
	{
		return false;
	}
	const TSharedPtr<IVerseCodeModelProgram> Broken = Compiler->Compile();
	TestTrue(TEXT("And fails to compile"), Broken.IsValid() && !Broken->Succeeded());

	FVerseCodeModelBuildInfo Failed;
	TestEqual(TEXT("The build info reads after a failed build"), CaptureRaisedErrors([&Failed]() { Failed = UVerseCodeModelTools::GetBuildInfo(); }), FString());
	TestTrue(TEXT("The state says the last build failed"), Failed.State == EVerseCodeModelBuildState::LastBuildFailed);
	TestTrue(TEXT("Which is reported, not succeeded"), Failed.bHasProgram && !Failed.bSucceeded);
	TestTrue(TEXT("The program generation moved"), Failed.ProgramGeneration > Built.ProgramGeneration);
	const FVerseCodeModelDiagnosticInfo* Error = Failed.Diagnostics.FindByPredicate([](const FVerseCodeModelDiagnosticInfo& Diagnostic) { return Diagnostic.bIsError; });
	if (TestNotNull(TEXT("The compiler's error is listed"), Error))
	{
		AddInfo(FString::Printf(TEXT("Error at %d:%d of %s: %s"), Error->Line, Error->Column, *Error->Path, *Error->Message));
		TestEqual(TEXT("At the line of the bad initializer"), Error->Line, 9);
		TestTrue(TEXT("In the snippet"), Error->Path.EndsWith(BuildSnippetPath));
		TestFalse(TEXT("With a message"), Error->Message.IsEmpty());
	}

	const FString Refused = CaptureRaisedErrors([]() { UVerseCodeModelTools::DiscardEdits(); });
	TestTrue(TEXT("Discarding is refused after a failed build, with the reason"), Refused.Contains(TEXT("not discarded while")));
	return true;
}

// Saving a class of the editor's program: the file on disk is rewritten with the edit. A snippet of a local compile lives in
// memory only, which the model refuses to save, so this test writes a file the editor builds.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetSaveClassTest, "System.VerseCodeModelToolset.SaveClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetSaveClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::BuildTests;
	using UE::VerseCodeModel::Toolset::Tests::FToolsetEditorTestFile;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetEditorTestFile Host(TEXT("vcm_toolset_save_host"), TEXT("vcm_toolset_save_host<public> := class:\n    Count<public>:int = 1\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_save_host")).ToString();
	const FString Errors = CaptureRaisedErrors([this, &Subject]()
	{
		UVerseCodeModelTools::SetValue(Subject, TEXT("Count"), TEXT("7"));
		TestTrue(TEXT("Modified before the save"), UVerseCodeModelTools::GetClassInfo(Subject).bIsModified);
		UVerseCodeModelTools::Save(Subject);
	});
	TestEqual(TEXT("The save raised nothing"), Errors, FString());

	FString OnDisk;
	if (TestTrue(TEXT("The file is there to read"), FFileHelper::LoadFileToString(OnDisk, *Host.GetFilePath())))
	{
		TestTrue(*FString::Printf(TEXT("The file has the saved value:\n%s"), *OnDisk), RemoveWhitespace(OnDisk).Contains(TEXT("Count<public>:int=7")));
	}

	TestTrue(TEXT("A class that does not exist is not saved"),
		CaptureRaisedErrors([&Host]() { UVerseCodeModelTools::Save(MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_save_missing")).ToString()); }).Contains(TEXT("No class at Verse path")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS