// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Compiler/VerseCodeModelLocalCompiler.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelVerseProjectRouteTestsPrivate
{

/** What a compile gave, in a form two routes can be compared by. */
struct FRouteResult
{
	bool bCompleted = false;

	bool bSucceeded = false;

	bool bBuiltOffGameThread = false;

	FString Route;

	/** One line per diagnostic, sorted: the path, the range, whether it is an error, and the message. */
	TArray<FString> Diagnostics;

	TSet<FString> ClassPaths;
};

/** The file of the first class of the editor's program whose source is a file to edit. Empty when it has none. */
static FString FindEditableSourceFile(const FVerseCodeModel& CodeModel)
{
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
		if (CodeModel.Source().IsSourceTextEditable(ClassPath) && !FilePath.IsEmpty() && FPaths::FileExists(FilePath))
		{
			return FilePath;
		}
	}

	return FString();
}

/** An asynchronous compile of Inputs, as the text editor asks for one, through Route, over the .vproject at VerseProjectFilePath when not empty. */
static FRouteResult CompileThroughRoute(FVerseCodeModelBuildInputs Inputs, UE::VerseCodeModel::ELocalProjectRoute Route, const FString& VerseProjectFilePath = FString())
{
	FRouteResult Result;
	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeShared<UE::VerseCodeModel::FLocalCompiler>(MoveTemp(Inputs), Route, VerseProjectFilePath);
	TSharedPtr<IVerseCodeModelProgram> Program;
	Compiler->CompileAsync(
		[&Program, &Result](TSharedPtr<IVerseCodeModelProgram> Compiled)
		{
			Program = MoveTemp(Compiled);
			Result.bCompleted = true;
		});

	// Completions are delivered as game thread tasks, which the test has to run itself: it is holding the game thread.
	const double Deadline = FPlatformTime::Seconds() + 300.0;
	while (!Result.bCompleted && FPlatformTime::Seconds() < Deadline)
	{
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.001f);
	}
	if (!Result.bCompleted || !Program.IsValid())
	{
		Result.bCompleted = false;
		return Result;
	}

	const UE::VerseCodeModel::FCompiledProgram& Compiled = UE::VerseCodeModel::FCompiledProgram::Get(*Program);
	Result.bSucceeded = Program->Succeeded();
	Result.bBuiltOffGameThread = Compiled.GetBuildRun().ThreadId != 0 && Compiled.GetBuildRun().ThreadId != GGameThreadId;
	Result.Route = Compiled.GetCompileTiming().Route;
	for (const FVerseCodeModelDiagnostic& Diagnostic : Program->GetDiagnostics())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("%s(%d:%d-%d:%d) %s %s"),
			*FPaths::ConvertRelativePathToFull(Diagnostic.Path), Diagnostic.Range.StartLine, Diagnostic.Range.StartColumn,
			Diagnostic.Range.EndLine, Diagnostic.Range.EndColumn, Diagnostic.bIsError ? TEXT("error") : TEXT("note"), *Diagnostic.Message));
	}
	Result.Diagnostics.Sort();

	const FVerseCodeModel CodeModel(Compiler);
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherAllClassVersePaths(ClassPaths);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		Result.ClassPaths.Add(FString(ClassPath.AsStringView()));
	}
	return Result;
}

/** The first line that differs between two sorted lists, or empty when they are the same. */
static FString DescribeFirstDifference(const TArray<FString>& First, const TArray<FString>& Second)
{
	for (int32 Index = 0; Index < FMath::Max(First.Num(), Second.Num()); ++Index)
	{
		const FString* FirstLine = First.IsValidIndex(Index) ? &First[Index] : nullptr;
		const FString* SecondLine = Second.IsValidIndex(Index) ? &Second[Index] : nullptr;
		if (FirstLine == nullptr || SecondLine == nullptr || *FirstLine != *SecondLine)
		{
			return FString::Printf(TEXT("line %d: '%s' against '%s'"), Index, FirstLine != nullptr ? **FirstLine : TEXT("(none)"), SecondLine != nullptr ? **SecondLine : TEXT("(none)"));
		}
	}
	return FString();
}

/** Compiles the same inputs through the .vproject and through the game-thread fallback, and checks they give the same. */
static void TestSameThroughBothRoutes(FAutomationTestBase& Test, const TCHAR* Label, TFunctionRef<TOptional<FVerseCodeModelBuildInputs>()> DescribeInputs, bool bExpectSuccess)
{
	using UE::VerseCodeModel::ELocalProjectRoute;

	TOptional<FVerseCodeModelBuildInputs> VerseProjectInputs = DescribeInputs();
	TOptional<FVerseCodeModelBuildInputs> GameThreadInputs = DescribeInputs();
	if (!Test.TestTrue(FString::Printf(TEXT("%s: the inputs are described, with a project source"), Label),
		VerseProjectInputs.IsSet() && GameThreadInputs.IsSet() && VerseProjectInputs->ProjectSource.IsValid()))
	{
		return;
	}

	const FRouteResult OverVerseProject = CompileThroughRoute(MoveTemp(VerseProjectInputs.GetValue()), ELocalProjectRoute::VerseProject);
	const FRouteResult OnGameThread = CompileThroughRoute(MoveTemp(GameThreadInputs.GetValue()), ELocalProjectRoute::GameThread);

	Test.AddInfo(FString::Printf(TEXT("%s: over the .vproject %d diagnostic(s), %d class(es); on the game thread %d diagnostic(s), %d class(es)."),
		Label, OverVerseProject.Diagnostics.Num(), OverVerseProject.ClassPaths.Num(), OnGameThread.Diagnostics.Num(), OnGameThread.ClassPaths.Num()));
	Test.TestTrue(FString::Printf(TEXT("%s: both compiles complete"), Label), OverVerseProject.bCompleted && OnGameThread.bCompleted);
	Test.TestEqual(FString::Printf(TEXT("%s: the first loaded the .vproject"), Label), OverVerseProject.Route, FString(TEXT("verse-project")));
	Test.TestEqual(FString::Printf(TEXT("%s: the second assembled its project on the game thread"), Label), OnGameThread.Route, FString(TEXT("game-thread-fallback")));
	Test.TestTrue(FString::Printf(TEXT("%s: the second built on the game thread"), Label), !OnGameThread.bBuiltOffGameThread);
	Test.TestEqual(FString::Printf(TEXT("%s: the compile succeeds as expected through the .vproject"), Label), OverVerseProject.bSucceeded, bExpectSuccess);
	Test.TestEqual(FString::Printf(TEXT("%s: both give the same success flag"), Label), OverVerseProject.bSucceeded, OnGameThread.bSucceeded);
	Test.TestEqual(FString::Printf(TEXT("%s: both give the same diagnostics"), Label),
		DescribeFirstDifference(OverVerseProject.Diagnostics, OnGameThread.Diagnostics), FString());
	Test.TestEqual(FString::Printf(TEXT("%s: no class is declared over the .vproject alone"), Label), OverVerseProject.ClassPaths.Difference(OnGameThread.ClassPaths).Num(), 0);
	Test.TestEqual(FString::Printf(TEXT("%s: no class is declared on the game thread alone"), Label), OnGameThread.ClassPaths.Difference(OverVerseProject.ClassPaths).Num(), 0);
}

} // namespace VerseCodeModelVerseProjectRouteTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The compile that loads its project from the .vproject on the thread that builds gives what the
// game-thread compile over a project Solaris assembles gives, its fallback: the same success flag, the
// same diagnostics and the same classes. A clean project, a snippet with an error, an override of a
// project file, and an override of no file.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelVerseProjectRouteEquivalenceTest, "System.VerseCodeModel.ProjectSource.VerseProjectRoute.SameAsGameThread", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelVerseProjectRouteEquivalenceTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelVerseProjectRouteTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program; the routes are not compared."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const TConstArrayView<FVerseCodeModelSourceOverride> WithoutOverride;

	TestSameThroughBothRoutes(*this, TEXT("Clean project"),
		[&HostCodeModel, WithoutOverride]
		{
			return HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
		},
		/*bExpectSuccess*/ true);

	TestSameThroughBothRoutes(*this, TEXT("Snippet with an error"),
		[&HostCodeModel, WithoutOverride]
		{
			TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
			if (Inputs.IsSet())
			{
				Inputs->Snippets.Add({ TEXT("vcm_route_broken_snippet.verse"), TEXT("route_broken_subject<public> := class:\n    Value<public>:int = \"not an int\"\n") });
			}
			return Inputs;
		},
		/*bExpectSuccess*/ false);

	const FString FilePath = FindEditableSourceFile(HostCodeModel);
	FString FileText;
	if (FilePath.IsEmpty() || !FFileHelper::LoadFileToString(FileText, *FilePath))
	{
		AddInfo(TEXT("The editor's program has no class in a file to edit; an override of a project file is not compared."));
	}
	else
	{
		const FVerseCodeModelSourceOverride Override{ FilePath, FileText + TEXT("\nroute_override_added<public> := class {}\n") };
		TestSameThroughBothRoutes(*this, TEXT("Override of a project file"),
			[&HostCodeModel, &Override]
			{
				return HostCodeModel.Source().DescribeInputsWithOverrides(MakeArrayView(&Override, 1));
			},
			/*bExpectSuccess*/ true);

		const FVerseCodeModelSourceOverride BrokenOverride{ FilePath, FileText + TEXT("\nroute_override_broken<public> := class:\n    Value<public>:int = \"not an int\"\n") };
		TestSameThroughBothRoutes(*this, TEXT("Override of a project file with an error"),
			[&HostCodeModel, &BrokenOverride]
			{
				return HostCodeModel.Source().DescribeInputsWithOverrides(MakeArrayView(&BrokenOverride, 1));
			},
			/*bExpectSuccess*/ false);
	}

	TestSameThroughBothRoutes(*this, TEXT("Override of no file of the project"),
		[&HostCodeModel, WithoutOverride]
		{
			TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
			if (Inputs.IsSet())
			{
				Inputs->Overrides.Add({ FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("vcm_route_no_such_file.verse")), TEXT("route_nowhere := class {}\n") });
			}
			return Inputs;
		},
		/*bExpectSuccess*/ false);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The fallback: a .vproject that is missing, or that does not load, sends the compile to the game
// thread over a project Solaris assembles, and it compiles there.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelVerseProjectRouteFallbackTest, "System.VerseCodeModel.ProjectSource.VerseProjectRoute.FallsBackToGameThread", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelVerseProjectRouteFallbackTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelVerseProjectRouteTestsPrivate;
	using UE::VerseCodeModel::ELocalProjectRoute;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program; the fallback is not checked."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const TConstArrayView<FVerseCodeModelSourceOverride> WithoutOverride;
	const FString TestDir = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VerseCodeModelTests"), FGuid::NewGuid().ToString()));

	{
		TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
		if (!TestTrue(TEXT("The inputs are described, with a project source"), Inputs.IsSet() && Inputs->ProjectSource.IsValid()))
		{
			return false;
		}

		const FRouteResult Missing = CompileThroughRoute(MoveTemp(Inputs.GetValue()), ELocalProjectRoute::VerseProject, FPaths::Combine(TestDir, TEXT("missing.vproject")));
		TestTrue(TEXT("Missing .vproject: the compile completes and compiles"), Missing.bCompleted && Missing.bSucceeded);
		TestEqual(TEXT("Missing .vproject: it assembled its project on the game thread"), Missing.Route, FString(TEXT("game-thread-fallback")));
		TestFalse(TEXT("Missing .vproject: it built on the game thread"), Missing.bBuiltOffGameThread);
	}

	{
		const FString MalformedPath = FPaths::Combine(TestDir, TEXT("malformed.vproject"));
		if (!TestTrue(TEXT("A malformed .vproject is written"), FFileHelper::SaveStringToFile(TEXT("{ this is not a project"), *MalformedPath)))
		{
			return false;
		}

		TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
		if (TestTrue(TEXT("The inputs are described again"), Inputs.IsSet()))
		{
			const FRouteResult Malformed = CompileThroughRoute(MoveTemp(Inputs.GetValue()), ELocalProjectRoute::VerseProject, MalformedPath);
			TestTrue(TEXT("Malformed .vproject: the compile completes and compiles"), Malformed.bCompleted && Malformed.bSucceeded);
			TestEqual(TEXT("Malformed .vproject: it assembled its project on the game thread"), Malformed.Route, FString(TEXT("game-thread-fallback")));
			TestFalse(TEXT("Malformed .vproject: it built on the game thread"), Malformed.bBuiltOffGameThread);
		}
	}

	IFileManager::Get().DeleteDirectory(*TestDir, /*RequireExists*/ false, /*Tree*/ true);

	{
		TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel.Source().DescribeInputsWithOverrides(WithoutOverride);
		if (TestTrue(TEXT("The inputs are described once more"), Inputs.IsSet()))
		{
			const FRouteResult Loaded = CompileThroughRoute(MoveTemp(Inputs.GetValue()), ELocalProjectRoute::VerseProject);
			TestTrue(TEXT("The .vproject the editor wrote: the compile completes and compiles"), Loaded.bCompleted && Loaded.bSucceeded);
			TestEqual(TEXT("The .vproject the editor wrote: it was loaded"), Loaded.Route, FString(TEXT("verse-project")));
			TestTrue(TEXT("The .vproject the editor wrote: it built off the game thread"), Loaded.bBuiltOffGameThread);
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
