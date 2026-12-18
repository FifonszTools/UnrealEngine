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
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelSourceOverrideTestsPrivate
{

const TCHAR* SubjectSnippet = TEXT(R"(
	override_subject<public> := class:
	    Width<public>:int = 5
)");

const TCHAR* TypedSnippet = TEXT(R"(
	override_subject<public> := class:
	    Width<public>:int = 5
	    Typed<public>:int = 42
)");

const TCHAR* BrokenSnippet = TEXT(R"(
	override_subject<public> := class:
	    Width<public>:int = "five"
)");

} // namespace VerseCodeModelSourceOverrideTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceOverrideCompilesVariantTest, "System.VerseCodeModel.SourceOverride.CompilesVariant", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceOverrideCompilesVariantTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelSourceOverrideTestsPrivate;

	const FVerseCodeModelTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("override_subject"));
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(SubjectPath);
	if (!TestFalse(TEXT("The class has a file"), FilePath.IsEmpty()))
	{
		return false;
	}

	const TOptional<FVerseCodeModelBuildInputs> Inputs = CodeModel.Source().DescribeInputsWithOverride({ FilePath, TypedSnippet });
	if (!TestTrue(TEXT("Inputs are described"), Inputs.IsSet()))
	{
		return false;
	}

	TestEqual(TEXT("The inputs hold one override"), Inputs->Overrides.Num(), 1);

	const TSharedRef<FVerseCodeModelCompiler> VariantCompiler = FVerseCodeModelCompiler::MakeLocal(Inputs.GetValue());
	const TSharedPtr<IVerseCodeModelProgram> VariantProgram = VariantCompiler->Compile();
	if (!TestTrue(TEXT("The variant compiles"), VariantProgram.IsValid() && VariantProgram->Succeeded()))
	{
		return false;
	}

	{
		const FVerseCodeModel VariantModel(VariantCompiler);
		const TSharedPtr<FVerseCodeModelClass> VariantSubject = VariantModel.FindClass(SubjectPath).Pin();
		TestTrue(TEXT("A model over the variant sees the typed field"), VariantSubject.IsValid() && VariantSubject->GetField(TEXT("Typed")).IsValid());
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("override_subject"));
	TestTrue(TEXT("The model's own program is left as it was"), Subject.IsValid() && !Subject->GetField(TEXT("Typed")).IsValid());
	TestFalse(TEXT("Nothing was saved: the file reads as before"), CodeModel.Source().GetSourceText(SubjectPath).Contains(TEXT("Typed")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceOverrideReportsErrorsTest, "System.VerseCodeModel.SourceOverride.ReportsErrors", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceOverrideReportsErrorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelSourceOverrideTestsPrivate;

	const FVerseCodeModelTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("override_subject")));
	const TOptional<FVerseCodeModelBuildInputs> Inputs = CodeModel.Source().DescribeInputsWithOverride({ FilePath, BrokenSnippet });
	if (!TestTrue(TEXT("Inputs are described"), Inputs.IsSet()))
	{
		return false;
	}

	const TSharedPtr<IVerseCodeModelProgram> VariantProgram = FVerseCodeModelCompiler::MakeLocal(Inputs.GetValue())->Compile();
	if (!TestTrue(TEXT("The broken variant fails"), VariantProgram.IsValid() && !VariantProgram->Succeeded()))
	{
		return false;
	}

	const FVerseCodeModelDiagnostic* Error = VariantProgram->GetDiagnostics().FindByPredicate(
		[](const FVerseCodeModelDiagnostic& Diagnostic)
		{
			return Diagnostic.bIsError;
		});
	TestTrue(TEXT("The error is reported against the overridden file, on the field's line"),
		Error != nullptr && FPaths::ConvertRelativePathToFull(Error->Path) == FilePath && Error->Range.StartLine == 2);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSourceOverrideReplacesOverrideTest, "System.VerseCodeModel.SourceOverride.ReplacesExistingOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSourceOverrideReplacesOverrideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSourceOverrideTestsPrivate;

	// A compiler whose inputs already override the snippet: the described inputs hold the new text alone.
	const FString SnippetPath = TEXT("vcm_source_override_snippet.verse");
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_source_override_tests");
	Inputs.Snippets.Add({ SnippetPath, SubjectSnippet });
	Inputs.Overrides.Add({ SnippetPath, TypedSnippet });
	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
	const FVerseCodeModel CodeModel(Compiler);

	TestFalse(TEXT("Nothing is described before the first compile"), CodeModel.Source().DescribeInputsWithOverride({ SnippetPath, BrokenSnippet }).IsSet());

	if (!TestTrue(TEXT("The compiler compiles"), Compiler->Compile().IsValid()))
	{
		return false;
	}

	const TOptional<FVerseCodeModelBuildInputs> Described = CodeModel.Source().DescribeInputsWithOverride({ SnippetPath, BrokenSnippet });
	if (!TestTrue(TEXT("Inputs are described"), Described.IsSet()))
	{
		return false;
	}

	TestEqual(TEXT("One override for the path"), Described->Overrides.Num(), 1);
	TestTrue(TEXT("Holding the new text"), Described->Overrides.Num() == 1 && Described->Overrides[0].Text == BrokenSnippet);
	TestEqual(TEXT("The snippet is kept"), Described->Snippets.Num(), 1);
	TestEqual(TEXT("And the Verse path"), Described->VersePath, FString(TEXT("/vcm_source_override_tests")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
