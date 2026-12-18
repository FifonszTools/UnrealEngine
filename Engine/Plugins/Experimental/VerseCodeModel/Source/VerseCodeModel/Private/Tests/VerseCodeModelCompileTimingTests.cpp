// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelLocalCompiler.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/Tuple.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelSubsystem.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelCompileTimingTestsPrivate
{

/** The compiles of a route that are timed; the first of them runs over a cold file cache and is reported apart. */
static constexpr int32 NumTimedRuns = 6;

/** One compile's figures, in seconds, as BRIEF.md of the worker-compile task defines them. */
struct FRunFigures
{
	double GameThreadSeconds = 0.0;

	double ProjectReadySeconds = 0.0;

	double BuildSeconds = 0.0;

	double SweepSeconds = 0.0;

	double TotalSeconds = 0.0;

	bool bSucceeded = false;

	bool bBuiltOffGameThread = false;

	bool bProjectReadyOnGameThread = false;

	FString Route;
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

/** Completions are delivered as game thread tasks, which a test has to run itself: it is holding the game thread. */
static bool PumpGameThreadUntil(TFunctionRef<bool()> IsDone, double TimeoutSeconds = 300.0)
{
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!IsDone())
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			return false;
		}

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.0005f);
	}
	return true;
}

/** One asynchronous compile of Inputs through Route, the way the text editor asks for one, with the figures its program recorded. */
static TOptional<FRunFigures> TimeCompile(FVerseCodeModelBuildInputs Inputs, UE::VerseCodeModel::ELocalProjectRoute Route)
{
	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeShared<UE::VerseCodeModel::FLocalCompiler>(MoveTemp(Inputs), Route);
	TSharedPtr<IVerseCodeModelProgram> Program;
	bool bCompleted = false;
	Compiler->CompileAsync(
		[&Program, &bCompleted](TSharedPtr<IVerseCodeModelProgram> Compiled)
		{
			Program = MoveTemp(Compiled);
			bCompleted = true;
		});

	if (!PumpGameThreadUntil([&bCompleted] { return bCompleted; }) || !Program.IsValid())
	{
		return TOptional<FRunFigures>();
	}

	const UE::VerseCodeModel::FCompiledProgram& Compiled = UE::VerseCodeModel::FCompiledProgram::Get(*Program);
	const UE::VerseCodeModel::FCompiledProgram::FCompileTiming& Timing = Compiled.GetCompileTiming();
	const bool bBuiltOnGameThread = Compiled.GetBuildRun().ThreadId == GGameThreadId;

	FRunFigures Figures;
	Figures.GameThreadSeconds = Timing.PrepareSeconds + Timing.PublishSeconds + (bBuiltOnGameThread ? Timing.BuildSeconds + Timing.SweepSeconds : 0.0);
	Figures.ProjectReadySeconds = Timing.ProjectReadySeconds;
	Figures.BuildSeconds = Timing.BuildSeconds;
	Figures.SweepSeconds = Timing.SweepSeconds;
	Figures.TotalSeconds = Timing.TotalSeconds;
	Figures.bSucceeded = Program->Succeeded();
	Figures.bBuiltOffGameThread = Compiled.GetBuildRun().ThreadId != 0 && !bBuiltOnGameThread;
	Figures.bProjectReadyOnGameThread = Timing.ProjectReadyThreadId == GGameThreadId;
	Figures.Route = Timing.Route;

	// Freed before the next run, so that no run's build shares the machine with the freeing of the one before it.
	Program.Reset();
	UE::VerseCodeModel::WaitForProgramDisposals();
	return Figures;
}

struct FFigureSummary
{
	double Median = 0.0;

	double Min = 0.0;

	double Max = 0.0;
};

static FFigureSummary Summarize(TArray<double> Values)
{
	FFigureSummary Summary;
	if (Values.IsEmpty())
	{
		return Summary;
	}

	Values.Sort();
	const int32 Num = Values.Num();
	Summary.Median = Num % 2 == 1 ? Values[Num / 2] : 0.5 * (Values[Num / 2 - 1] + Values[Num / 2]);
	Summary.Min = Values[0];
	Summary.Max = Values[Num - 1];
	return Summary;
}

/** Logs one line per figure of the warm runs, and the cold run apart, in a form the task notes copy from. */
static void ReportRoute(FAutomationTestBase& Test, const FString& Label, TConstArrayView<FRunFigures> Runs)
{
	const auto ReportFigure = [&Test, &Label, Runs](const TCHAR* Figure, TFunctionRef<double(const FRunFigures&)> Read)
	{
		TArray<double> Warm;
		for (int32 Index = 1; Index < Runs.Num(); ++Index)
		{
			Warm.Add(Read(Runs[Index]));
		}
		const FFigureSummary Summary = Summarize(MoveTemp(Warm));
		const FString Line = FString::Printf(TEXT("VCMTIMING label=%s route=%s figure=%s runs=%d median=%.4f min=%.4f max=%.4f spread=%.4f cold=%.4f"),
			*Label, *Runs[0].Route, Figure, Runs.Num() - 1, Summary.Median, Summary.Min, Summary.Max, Summary.Max - Summary.Min, Read(Runs[0]));
		UE_LOGF(LogVerseCodeModel, Display, "%ls", *Line);
		Test.AddInfo(Line);
	};

	ReportFigure(TEXT("1-game-thread"), [](const FRunFigures& Run) { return Run.GameThreadSeconds; });
	ReportFigure(TEXT("2-project-ready"), [](const FRunFigures& Run) { return Run.ProjectReadySeconds; });
	ReportFigure(TEXT("3-build"), [](const FRunFigures& Run) { return Run.BuildSeconds; });
	ReportFigure(TEXT("3b-sweep"), [](const FRunFigures& Run) { return Run.SweepSeconds; });
	ReportFigure(TEXT("4-total"), [](const FRunFigures& Run) { return Run.TotalSeconds; });

	for (int32 Index = 0; Index < Runs.Num(); ++Index)
	{
		const FRunFigures& Run = Runs[Index];
		UE_LOGF(LogVerseCodeModel, Display, "VCMTIMINGRUN label=%ls route=%ls run=%d f1=%.4f f2=%.4f f3=%.4f sweep=%.4f f4=%.4f off-game-thread=%d project-ready-on-game-thread=%d succeeded=%d",
			*Label, *Run.Route, Index, Run.GameThreadSeconds, Run.ProjectReadySeconds, Run.BuildSeconds, Run.SweepSeconds, Run.TotalSeconds,
			Run.bBuiltOffGameThread ? 1 : 0, Run.bProjectReadyOnGameThread ? 1 : 0, Run.bSucceeded ? 1 : 0);
	}
}

/** Times NumTimedRuns compiles of the same typed edit; false when one of them did not compile. */
static bool TimeRoute(FAutomationTestBase& Test, const FString& Label, UE::VerseCodeModel::ELocalProjectRoute Route, TFunctionRef<TOptional<FVerseCodeModelBuildInputs>()> DescribeInputs, TArray<FRunFigures>& OutRuns)
{
	for (int32 Run = 0; Run < NumTimedRuns; ++Run)
	{
		TOptional<FVerseCodeModelBuildInputs> Inputs = DescribeInputs();
		if (!Test.TestTrue(FString::Printf(TEXT("%s: the inputs of run %d are described"), *Label, Run), Inputs.IsSet()))
		{
			return false;
		}

		const TOptional<FRunFigures> Figures = TimeCompile(MoveTemp(Inputs.GetValue()), Route);
		if (!Test.TestTrue(FString::Printf(TEXT("%s: run %d completes"), *Label, Run), Figures.IsSet())
			|| !Test.TestTrue(FString::Printf(TEXT("%s: run %d compiles"), *Label, Run), Figures->bSucceeded))
		{
			return false;
		}
		OutRuns.Add(*Figures);
	}

	ReportRoute(Test, Label, OutRuns);
	return true;
}

} // namespace VerseCodeModelCompileTimingTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The four figures of a compile of typed text, the way the text editor asks for one: an override of a
// file of the editor's program, compiled asynchronously over the project source the editor's compiler
// hands out. Measures; fails only when a compile does.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCompileTimingTypedEditTest, "System.VerseCodeModel.Compiler.Timing.TypedEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCompileTimingTypedEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelCompileTimingTestsPrivate;

	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || CodeModelSubsystem->GetCodeModel().GetState() != EVerseCodeModelState::Available)
	{
		AddInfo(TEXT("The editor has no Verse program; nothing is timed."));
		return true;
	}

	const FVerseCodeModel& HostCodeModel = CodeModelSubsystem->GetCodeModel();
	const FString FilePath = FindEditableSourceFile(HostCodeModel);
	FString FileText;
	if (FilePath.IsEmpty() || !FFileHelper::LoadFileToString(FileText, *FilePath))
	{
		AddInfo(TEXT("The editor's program has no class in a file to edit; nothing is timed."));
		return true;
	}

	// The typed edit: a class of its own at the end of the file, which nothing else in the project names.
	const FVerseCodeModelSourceOverride Override{ FilePath, FileText + TEXT("\ncompile_timing_typed<public> := class {}\n") };
	const TConstArrayView<FVerseCodeModelSourceOverride> WithOverride = MakeArrayView(&Override, 1);
	AddInfo(FString::Printf(TEXT("The typed edit overrides %s."), *FilePath));

	const auto DescribeInputs = [&HostCodeModel, WithOverride]
	{
		return HostCodeModel.Source().DescribeInputsWithOverrides(WithOverride);
	};

	// Each route in turn, the same typed edit, with as many runs.
	const TPair<const TCHAR*, UE::VerseCodeModel::ELocalProjectRoute> Routes[] = {
		{ TEXT("verse-project"), UE::VerseCodeModel::ELocalProjectRoute::VerseProject },
		// The fallback, for its game-thread time: the deep copy it replaces is gone with the changes it needed.
		{ TEXT("game-thread-fallback"), UE::VerseCodeModel::ELocalProjectRoute::GameThread },
	};
	for (const TPair<const TCHAR*, UE::VerseCodeModel::ELocalProjectRoute>& Route : Routes)
	{
		TArray<FRunFigures> Runs;
		TimeRoute(*this, Route.Key, Route.Value, DescribeInputs, Runs);
	}
	return true;
}

#endif // WITH_AUTOMATION_TESTS
