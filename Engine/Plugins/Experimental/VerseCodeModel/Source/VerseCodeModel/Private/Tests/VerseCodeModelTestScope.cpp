// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelTestScope.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRenames.h"

namespace UE::VerseCodeModel::Tests
{

const FString TestVersePath = TEXT("/vcm_tests");

const FString EpicTestVersePath = TEXT("/UnrealEngine.com/vcm_tests");

const FString TestVerseFileName = TEXT("vcm_test_snippet.verse");

/**
 * At the top level of a snippet, which every test snippet indents by one tab. A string held as an int: the analyzer
 * reports it without dropping the snippet's other declarations from the program.
 */
const FString BrokenDeclaration = TEXT("\n\tvcm_broken_build := class:\n\t    Value:int = \"not an int\"\n");

/**
 * Whether a compiler error with Message reads as a definition not being found. Matched on the compiler's wording, as a
 * diagnostic carries no code here: a message the compiler rewords stops matching.
 */
static bool IsMissingDefinitionMessage(const FString& Message)
{
	// ErrSemantic_UnknownIdentifier and its variants, the analyzer's unknown member, and ErrSemantic_AsyncRequiresTaskClass.
	return Message.StartsWith(TEXT("Unknown identifier"), ESearchCase::CaseSensitive)
		|| Message.StartsWith(TEXT("Unknown member"), ESearchCase::CaseSensitive)
		|| Message.Contains(TEXT("no task class exists"), ESearchCase::CaseSensitive);
}

/** What to tell a test's author when Program, compiled in PackageMode, may have failed for a native package the scope left out; empty otherwise. */
static FString MakeLeftOutPackageHint(EVerseCodeModelPackageMode PackageMode, const IVerseCodeModelProgram& Program)
{
	const bool bMayLackNativePackage = !Program.Succeeded()
		&& PackageMode == EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets
		&& Program.GetDiagnostics().ContainsByPredicate(
			[](const FVerseCodeModelDiagnostic& Diagnostic)
			{
				return Diagnostic.bIsError && IsMissingDefinitionMessage(Diagnostic.Message);
			});
	if (!bMayLackNativePackage)
	{
		return FString();
	}

	return TEXT("The scope compiles over only the native packages its files name, so a native definition a file reaches without spelling its ")
		TEXT("Verse path is not found: `message` or `Print` with no using, the task class of an async function, a type the test adds. If an ")
		TEXT("error above is one of these, state its Verse path with FVerseCodeModelTestScope::MakeWithNativePaths, or give the scope ")
		TEXT("EVerseCodeModelPackageMode::NativePackagesWithSnippets.");
}

static void LogDiagnostics(EVerseCodeModelPackageMode PackageMode, const IVerseCodeModelProgram& Program)
{
	for (const FVerseCodeModelDiagnostic& Diagnostic : Program.GetDiagnostics())
	{
		UE_LOGF(LogVerseCodeModel, Display, "Verse diagnostic (%ls) at line %d: %ls",
			Diagnostic.bIsError ? TEXT("error") : TEXT("warning or note"), Diagnostic.Line, *Diagnostic.Message);
	}

	const FString Hint = MakeLeftOutPackageHint(PackageMode, Program);
	UE_CLOGF(!Hint.IsEmpty(), LogVerseCodeModel, Display, "%ls", *Hint);
}

static bool ReportSnippetCompiled(FAutomationTestBase& Test, bool bBuilt, const FString& SnippetText, const IVerseCodeModelProgram* Program, const FString& Hint)
{
	if (!Test.TestTrue(TEXT("Snippet compiled"), bBuilt))
	{
		FString Report = FString::Printf(TEXT("The snippet did not compile:\n%s"), *SnippetText);
		if (Program != nullptr)
		{
			for (const FVerseCodeModelDiagnostic& Diagnostic : Program->GetDiagnostics())
			{
				Report += FString::Printf(TEXT("\nLine %d: %s"), Diagnostic.Line, *Diagnostic.Message);
			}
		}
		if (!Hint.IsEmpty())
		{
			Report += TEXT("\n") + Hint;
		}
		Test.AddError(Report);
	}

	return bBuilt;
}

FVerseCodeModelTestScope::FVerseCodeModelTestScope(const FString& InSnippetText)
	: FVerseCodeModelTestScope(InSnippetText, TArray<FString>())
{
}

FVerseCodeModelTestScope::FVerseCodeModelTestScope(const FString& InSnippetText, EVerseCodeModelTestRoot InRoot)
	: FVerseCodeModelTestScope(InSnippetText, TArray<FString>(), InRoot)
{
}

FVerseCodeModelTestScope::FVerseCodeModelTestScope(
	const FString& InSnippetText,
	const TArray<FString>& InOtherFileTexts,
	EVerseCodeModelTestRoot InRoot,
	EVerseCodeModelPackageMode InPackageMode,
	const TArray<FString>& InNativeVersePaths)
	: SnippetText(InSnippetText)
	, Root(InRoot)
	, PackageMode(InPackageMode)
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = InPackageMode;
	Inputs.NativeVersePaths = InNativeVersePaths;
	Inputs.VersePath = Root == EVerseCodeModelTestRoot::Epic ? EpicTestVersePath : TestVersePath;
	Inputs.Snippets.Add({ TestVerseFileName, SnippetText });
	for (int32 Index = 0; Index < InOtherFileTexts.Num(); ++Index)
	{
		Inputs.Snippets.Add({ FString::Printf(TEXT("vcm_test_snippet_%d.verse"), Index + 1), InOtherFileTexts[Index] });
	}

	Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	bBuilt = Program.IsValid() && Program->Succeeded();
	if (Program.IsValid())
	{
		LogDiagnostics(PackageMode, *Program);
	}

	if (bBuilt)
	{
		CodeModel = MakeUnique<FVerseCodeModel>(Compiler.ToSharedRef());
	}
}

FVerseCodeModelTestScope::~FVerseCodeModelTestScope() = default;

FVerseCodeModelTestScope FVerseCodeModelTestScope::MakeWithNativePaths(const FString& InSnippetText, const TArray<FString>& InNativeVersePaths)
{
	return FVerseCodeModelTestScope(InSnippetText, TArray<FString>(), EVerseCodeModelTestRoot::User, EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets, InNativeVersePaths);
}

bool FVerseCodeModelTestScope::ReportCompiled(FAutomationTestBase& Test) const
{
	return ReportSnippetCompiled(Test, bBuilt, SnippetText, Compiler->GetProgram().Pin().Get(), GetLeftOutPackageHint());
}

FString FVerseCodeModelTestScope::GetLeftOutPackageHint() const
{
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->GetProgram().Pin();
	return Program.IsValid() ? MakeLeftOutPackageHint(PackageMode, *Program) : FString();
}

const FVerseCodeModel& FVerseCodeModelTestScope::GetCodeModel() const
{
	return GetMutableCodeModel();
}

FVerseCodeModel& FVerseCodeModelTestScope::GetMutableCodeModel() const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model: check ReportCompiled first."));
	return *CodeModel;
}

TSharedPtr<FVerseCodeModelClass> FVerseCodeModelTestScope::FindSubjectClass(FAutomationTestBase& Test, const FString& ClassName) const
{
	const TSharedPtr<FVerseCodeModelClass> Class = GetCodeModel().FindClass(MakeTestVersePath(ClassName, Root)).Pin();
	Test.TestNotNull(*FString::Printf(TEXT("'%s' resolved"), *ClassName), Class.Get());
	return Class;
}

bool FVerseCodeModelTestScope::RegenerateSource(FAutomationTestBase& Test, const FString& ClassName, FString& OutSourceText) const
{
	return Test.TestTrue(TEXT("Regenerated"), GetCodeModel().Source().RegenerateClassSourceText(MakeTestVersePath(ClassName, Root), OutSourceText));
}

bool FVerseCodeModelTestScope::Recompile() const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to compile for: check ReportCompiled first."));
	Compiler->SaveSourceText(TestVerseFileName, SnippetText);
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	LogDiagnostics(PackageMode, *Program);
	return Program->Succeeded();
}

bool FVerseCodeModelTestScope::RecompileWithTexts(const FString& InSnippetText, const TArray<FString>& InOtherFileTexts) const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to compile for: check ReportCompiled first."));
	// A scope cannot save, so what a save would have recorded is recorded here.
	CodeModel->Renames->RecordAllRenamesSaved();
	Compiler->SaveSourceText(TestVerseFileName, InSnippetText);
	for (int32 Index = 0; Index < InOtherFileTexts.Num(); ++Index)
	{
		const FString OtherFileName = FString::Printf(TEXT("vcm_test_snippet_%d.verse"), Index + 1);
		if (!Compiler->SaveSourceText(OtherFileName, InOtherFileTexts[Index]))
		{
			UE_LOGF(LogVerseCodeModel, Error, "The scope's compiler does not take '%ls'.", *OtherFileName);
			return false;
		}
	}
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	LogDiagnostics(PackageMode, *Program);
	return Program->Succeeded();
}

bool FVerseCodeModelTestScope::RecompileWithFiles(const FString& InSnippetText, const TMap<FString, FString>& FileTexts) const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to compile for: check ReportCompiled first."));
	CodeModel->Renames->RecordAllRenamesSaved();
	Compiler->SaveSourceText(TestVerseFileName, InSnippetText);
	for (const TPair<FString, FString>& FileText : FileTexts)
	{
		if (!Compiler->SaveSourceText(FileText.Key, FileText.Value))
		{
			UE_LOGF(LogVerseCodeModel, Error, "The scope's compiler does not take '%ls'.", *FileText.Key);
			return false;
		}
	}
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	LogDiagnostics(PackageMode, *Program);
	return Program->Succeeded();
}

bool FVerseCodeModelTestScope::RecompileWithClassFiles(const FString& InSnippetText, TConstArrayView<UE::Core::FVersePath> ClassVersePaths) const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to compile for: check ReportCompiled first."));
	TMap<FString, FString> FileTexts;
	for (const UE::Core::FVersePath& ClassVersePath : ClassVersePaths)
	{
		const FString FilePath = CodeModel->Source().GetClassSourceFilePath(ClassVersePath);
		FString Text;
		if (FilePath.IsEmpty() || !CodeModel->Source().RegenerateClassSourceText(ClassVersePath, Text))
		{
			UE_LOGF(LogVerseCodeModel, Error, "'%ls' is not regenerated: its file is '%ls'.", *ClassVersePath.ToString(), *FilePath);
			return false;
		}
		FileTexts.Add(FilePath, MoveTemp(Text));
	}
	return RecompileWithFiles(InSnippetText, FileTexts);
}

bool FVerseCodeModelTestScope::RecompileBroken(FAutomationTestBase& Test) const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to compile for: check ReportCompiled first."));
	Compiler->SaveSourceText(TestVerseFileName, SnippetText + BrokenDeclaration);
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	LogDiagnostics(PackageMode, *Program);
	return Test.TestFalse(TEXT("The broken snippet failed to compile"), Program->Succeeded());
}

void FVerseCodeModelTestScope::SimulateEmptyBuild() const
{
	checkf(CodeModel.IsValid(), TEXT("The snippet did not build, so the scope has no code model to simulate a build for: check ReportCompiled first."));
	Compiler->OnCompileFinished().Broadcast(/*bSucceeded*/ true, /*bCompiledAnything*/ false);
}

UE::Core::FVersePath FVerseCodeModelTestScope::MakeTestVersePath(const FString& RelativePath, EVerseCodeModelTestRoot InRoot)
{
	return UE::VerseCodeModel::Private::MakeVersePath(
		FString::Printf(TEXT("%s/%s"), InRoot == EVerseCodeModelTestRoot::Epic ? *EpicTestVersePath : *TestVersePath, *RelativePath));
}

FString StripWhitespace(const FString& Text)
{
	FString Result = Text;
	Result.ReplaceInline(TEXT(" "), TEXT(""));
	Result.ReplaceInline(TEXT("\t"), TEXT(""));
	Result.ReplaceInline(TEXT("\r"), TEXT(""));
	Result.ReplaceInline(TEXT("\n"), TEXT(""));
	return Result;
}

int32 ImportMembersCountingFields(FVerseCodeModelClass& Class, const FString& Text)
{
	const int32 NumBefore = Class.GetMutableFields().Num();
	return Class.ImportMembersVerseText(Text) ? Class.GetMutableFields().Num() - NumBefore : INDEX_NONE;
}

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
