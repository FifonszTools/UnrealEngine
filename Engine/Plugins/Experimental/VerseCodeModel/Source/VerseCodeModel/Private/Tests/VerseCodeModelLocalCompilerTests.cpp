// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/UnrealString.h"
#include "Misc/Paths.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelLocalCompilerTestsPrivate
{

const FString SnippetPath = TEXT("vcm_local_compiler_snippet.verse");

const FString SnippetText = TEXT(R"(
	local_compiler_subject<public> := class:
	    Value<public>:int = 1
)");

const FString BrokenSnippetText = TEXT(R"(
	local_compiler_subject<public> := class:
	    Value<public>:int = "not an int"
)");

FVerseCodeModelBuildInputs MakeSnippetInputs()
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_local_compiler_tests");
	Inputs.Snippets.Add({ SnippetPath, SnippetText });
	return Inputs;
}

TSharedRef<FVerseCodeModelCompiler> MakeSnippetCompiler()
{
	return FVerseCodeModelCompiler::MakeLocal(MakeSnippetInputs());
}

bool Compiles(FVerseCodeModelCompiler& Compiler)
{
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler.Compile();
	return Program.IsValid() && Program->Succeeded();
}

} // namespace VerseCodeModelLocalCompilerTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelLocalCompilerSaveSnippetTest, "System.VerseCodeModel.Compiler.LocalSaveReplacesSnippet", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelLocalCompilerSaveSnippetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelLocalCompilerTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler();
	if (!TestTrue(TEXT("The snippet compiles"), Compiles(*Compiler)))
	{
		return false;
	}

	TestTrue(TEXT("A snippet's text is saved"), Compiler->SaveSourceText(SnippetPath, BrokenSnippetText));
	TestTrue(TEXT("The saved text is not compiled until Compile"), Compiler->GetProgram().Pin()->Succeeded());
	TestFalse(TEXT("The next compile reads the saved text"), Compiles(*Compiler));

	TestTrue(TEXT("The snippet's text is saved back"), Compiler->SaveSourceText(SnippetPath, SnippetText));
	TestTrue(TEXT("The compile after reads it too"), Compiles(*Compiler));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelLocalCompilerSaveOverriddenSnippetTest, "System.VerseCodeModel.Compiler.LocalSaveReplacesSnippetOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelLocalCompilerSaveOverriddenSnippetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelLocalCompilerTestsPrivate;

	// A snippet with an override of itself, as inputs described for a variant of a program can hold: the override wins.
	FVerseCodeModelBuildInputs Inputs = MakeSnippetInputs();
	Inputs.Overrides.Add({ SnippetPath, BrokenSnippetText });
	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
	if (!TestFalse(TEXT("The override is compiled in place of the snippet's text"), Compiles(*Compiler)))
	{
		return false;
	}

	TestTrue(TEXT("The snippet's text is saved"), Compiler->SaveSourceText(SnippetPath, SnippetText));
	TestTrue(TEXT("The next compile reads the saved text, not the override's"), Compiles(*Compiler));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelLocalCompilerSaveNewFileTest, "System.VerseCodeModel.Compiler.LocalSaveRefusesNewFile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelLocalCompilerSaveNewFileTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelLocalCompilerTestsPrivate;

	// Where SaveClass would write a class added in a file of its own: a path no package of the project holds yet.
	const FString NewFilePath = FPaths::Combine(FPaths::ProjectContentDir(), TEXT("vcm_local_compiler_new_file.verse"));

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler();
	TestFalse(TEXT("Nothing compiled yet: the path cannot be checked, so it is not saved"), Compiler->SaveSourceText(NewFilePath, SnippetText));

	if (!TestTrue(TEXT("The snippet compiles"), Compiles(*Compiler)))
	{
		return false;
	}

	TestFalse(TEXT("A file the project does not have is not saved"), Compiler->SaveSourceText(NewFilePath, SnippetText));
	TestTrue(TEXT("The refused save leaves nothing for the next compile to trip on"), Compiles(*Compiler));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelLocalCompilerModelAfterFailureTest, "System.VerseCodeModel.Compiler.ModelOverFailedProgram", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelLocalCompilerModelAfterFailureTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelLocalCompilerTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler();
	Compiler->SaveSourceText(SnippetPath, BrokenSnippetText);
	if (!TestFalse(TEXT("The broken snippet fails to compile"), Compiles(*Compiler)))
	{
		return false;
	}

	// Made after the failure, so no compile event tells the model about it: it has to read it off the program it is given.
	FVerseCodeModel CodeModel(Compiler);
	TestEqual(TEXT("A model over a failed program starts failed"),
		FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::LastBuildFailed)));

	Compiler->SaveSourceText(SnippetPath, SnippetText);
	TestTrue(TEXT("The fixed snippet compiles"), Compiles(*Compiler));
	TestEqual(TEXT("The compile recovers the model"),
		FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::Available)));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelLocalCompilerDiagnosticRangeTest, "System.VerseCodeModel.Compiler.DiagnosticRange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelLocalCompilerDiagnosticRangeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelLocalCompilerTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler();
	Compiler->SaveSourceText(SnippetPath, BrokenSnippetText);
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	if (!TestTrue(TEXT("The broken snippet fails to compile"), Program.IsValid() && !Program->Succeeded()))
	{
		return false;
	}

	const FVerseCodeModelDiagnostic* Error = Program->GetDiagnostics().FindByPredicate(
		[](const FVerseCodeModelDiagnostic& Diagnostic)
		{
			return Diagnostic.bIsError;
		});
	if (!TestNotNull(TEXT("The compile reports an error"), Error))
	{
		return false;
	}

	// The snippet's text starts with a line break, so the field is on the third line.
	TestEqual(TEXT("The error is about the snippet"), Error->Path, SnippetPath);
	TestEqual(TEXT("The range starts on the field's line, counted from zero"), Error->Range.StartLine, 2);
	TestEqual(TEXT("The range starts where the compiler's one-based line says"), Error->Range.StartLine, Error->Line - 1);
	TestEqual(TEXT("The range starts at the compiler's one-based column"), Error->Range.StartColumn, Error->Column - 1);
	TestTrue(TEXT("The range names a span, not a point"),
		Error->Range.EndLine > Error->Range.StartLine
		|| (Error->Range.EndLine == Error->Range.StartLine && Error->Range.EndColumn > Error->Range.StartColumn));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
