// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelDebug.h"
#include "Async/TaskGraphInterfaces.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreGlobals.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UObjectGlobals.h"
#include "VerseCodeModel.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelAsyncCompileTestsPrivate
{

/**
 * A compiler over one snippet declaring one class, in a package of its own so that several compile side by side.
 * NumFillerClasses more classes make the build as long as a test needs it to be.
 */
TSharedRef<FVerseCodeModelCompiler> MakeSnippetCompiler(
	const TCHAR* Name,
	bool bBroken = false,
	int32 NumFillerClasses = 0,
	EVerseCodeModelPackageMode PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests)
{
	FString Text = FString::Printf(TEXT("\nasync_compile_subject_%s<public> := class:\n    Value<public>:int = %s\n"), Name, bBroken ? TEXT("\"not an int\"") : TEXT("1"));
	for (int32 Index = 0; Index < NumFillerClasses; ++Index)
	{
		Text += FString::Printf(TEXT("\nasync_compile_filler_%s_%d<public> := class(async_compile_subject_%s):\n    Filler%d<public>:int = %d\n"), Name, Index, Name, Index, Index);
	}

	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = PackageMode;
	Inputs.VersePath = FString::Printf(TEXT("/vcm_async_compile_tests_%s"), Name);
	Inputs.Snippets.Add({ FString::Printf(TEXT("vcm_async_compile_%s.verse"), Name), MoveTemp(Text) });
	return FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
}

/** An asynchronous compile and what its completion was handed. */
struct FRequest
{
	explicit FRequest(const TSharedRef<FVerseCodeModelCompiler>& Compiler)
	{
		Compiler->CompileAsync(
			[State = State](TSharedPtr<IVerseCodeModelProgram> Program)
			{
				++State->NumCalls;
				State->Program = MoveTemp(Program);
			});
	}

	bool IsCompleted() const
	{
		return State->NumCalls > 0;
	}

	int32 GetNumCalls() const
	{
		return State->NumCalls;
	}

	const TSharedPtr<IVerseCodeModelProgram>& GetProgram() const
	{
		return State->Program;
	}

	bool Succeeded() const
	{
		return State->Program.IsValid() && State->Program->Succeeded();
	}

	UE::VerseCodeModel::FCompiledProgram::FBuildRun GetBuildRun() const
	{
		return State->Program.IsValid() ? UE::VerseCodeModel::FCompiledProgram::Get(*State->Program).GetBuildRun() : UE::VerseCodeModel::FCompiledProgram::FBuildRun();
	}

	/** Zero when no build ran. */
	uint32 GetBuildThreadId() const
	{
		return GetBuildRun().ThreadId;
	}

private:
	struct FState
	{
		int32 NumCalls = 0;

		TSharedPtr<IVerseCodeModelProgram> Program;
	};

	TSharedRef<FState> State = MakeShared<FState>();
};

/** Completions are delivered as game thread tasks, which a test has to run itself: it is holding the game thread. */
bool PumpGameThreadUntil(TFunctionRef<bool()> IsDone, double TimeoutSeconds = 120.0)
{
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	while (!IsDone())
	{
		if (FPlatformTime::Seconds() > Deadline)
		{
			return false;
		}

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.001f);
	}
	return true;
}

bool RanAtTheSameTime(const UE::VerseCodeModel::FCompiledProgram::FBuildRun& Build, const UE::VerseCodeModel::FCompiledProgram::FBuildRun& OtherBuild)
{
	return Build.StartSeconds < OtherBuild.EndSeconds && OtherBuild.StartSeconds < Build.EndSeconds;
}

} // namespace VerseCodeModelAsyncCompileTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAsyncCompileOffGameThreadTest, "System.VerseCodeModel.Compiler.AsyncBuildsOffGameThread", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAsyncCompileOffGameThreadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAsyncCompileTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("single"));
	const FRequest Request(Compiler);
	TestFalse(TEXT("The request returns before the compile is over"), Request.IsCompleted());
	TestFalse(TEXT("There is no current program while the build is in flight"), Compiler->GetProgram().IsValid());

	if (!TestTrue(TEXT("The compile completes"), PumpGameThreadUntil([&Request] { return Request.IsCompleted(); })))
	{
		return false;
	}

	TestTrue(TEXT("The snippet compiles"), Request.Succeeded());
	TestTrue(TEXT("The completion is handed the current program"), Request.GetProgram() == Compiler->GetProgram().Pin());
	TestTrue(TEXT("A build ran"), Request.GetBuildThreadId() != 0);
	TestTrue(TEXT("The build ran off the game thread"), Request.GetBuildThreadId() != GGameThreadId);

	const TSharedPtr<IVerseCodeModelProgram> Synchronous = Compiler->Compile();
	TestTrue(TEXT("The same inputs compile the same on the game thread"), Synchronous.IsValid() && Synchronous->Succeeded());
	TestEqual(TEXT("With the same diagnostics"), Synchronous->GetDiagnostics().Num(), Request.GetProgram()->GetDiagnostics().Num());
	TestTrue(TEXT("A synchronous compile builds on the game thread"), UE::VerseCodeModel::FCompiledProgram::Get(*Synchronous).GetBuildRun().ThreadId == GGameThreadId);
	TestEqual(TEXT("The completion is called once"), Request.GetNumCalls(), 1);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A build that runs off the game thread also sweeps its program for what a reader derives from it, and
// the first reader of that program takes the sweep rather than make its own. It reads what a reader
// that sweeps the program itself reads.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAsyncCompilePrebuiltMapsTest, "System.VerseCodeModel.Compiler.AsyncBuildSweepsForItsReader", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAsyncCompilePrebuiltMapsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAsyncCompileTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("swept"));
	const FRequest Request(Compiler);
	if (!TestTrue(TEXT("The compile completes"), PumpGameThreadUntil([&Request] { return Request.IsCompleted(); }))
		|| !TestTrue(TEXT("The snippet compiles"), Request.Succeeded()))
	{
		return false;
	}

	const UE::VerseCodeModel::FCompiledProgram& AsyncProgram = UE::VerseCodeModel::FCompiledProgram::Get(*Request.GetProgram());
	TestTrue(TEXT("A build off the game thread sweeps its program"), AsyncProgram.HasPrebuiltMaps());

	TArray<FString> AsyncClassPaths;
	{
		const FVerseCodeModel AsyncCodeModel(Compiler);
		TestFalse(TEXT("The program's first reader takes the sweep"), AsyncProgram.HasPrebuiltMaps());

		const FVerseCodeModelMemoryReport AsyncReport = AsyncCodeModel.Debug().GetMemoryReport();
		TestTrue(TEXT("The memory report says the sweep ran off the game thread"), AsyncReport.bLastCacheBuildOffGameThread);
		TestEqual(TEXT("And gives the time the sweep took there"), AsyncReport.LastCacheBuildSeconds, AsyncProgram.GetPrebuiltMapsSeconds());

		TArray<UE::Core::FVersePath> ClassPaths;
		AsyncCodeModel.Query().GatherAllClassVersePaths(ClassPaths);
		for (const UE::Core::FVersePath& ClassPath : ClassPaths)
		{
			AsyncClassPaths.Add(ClassPath.ToString());
		}
	}

	TArray<FString> SecondReaderClassPaths;
	{
		const FVerseCodeModel SecondCodeModel(Compiler);
		TestFalse(TEXT("A second reader sweeps the program itself, on the game thread"), SecondCodeModel.Debug().GetMemoryReport().bLastCacheBuildOffGameThread);
		TArray<UE::Core::FVersePath> ClassPaths;
		SecondCodeModel.Query().GatherAllClassVersePaths(ClassPaths);
		for (const UE::Core::FVersePath& ClassPath : ClassPaths)
		{
			SecondReaderClassPaths.Add(ClassPath.ToString());
		}
	}

	const TSharedPtr<IVerseCodeModelProgram> Synchronous = Compiler->Compile();
	if (!TestTrue(TEXT("The same inputs compile on the game thread"), Synchronous.IsValid() && Synchronous->Succeeded()))
	{
		return false;
	}
	TestFalse(TEXT("A build on the game thread leaves the sweep to the reader"), UE::VerseCodeModel::FCompiledProgram::Get(*Synchronous).HasPrebuiltMaps());

	TArray<FString> SynchronousClassPaths;
	{
		const FVerseCodeModel SynchronousCodeModel(Compiler);
		TArray<UE::Core::FVersePath> ClassPaths;
		SynchronousCodeModel.Query().GatherAllClassVersePaths(ClassPaths);
		for (const UE::Core::FVersePath& ClassPath : ClassPaths)
		{
			SynchronousClassPaths.Add(ClassPath.ToString());
		}
	}

	AsyncClassPaths.Sort();
	SecondReaderClassPaths.Sort();
	SynchronousClassPaths.Sort();
	TestTrue(TEXT("The program declares classes"), !SynchronousClassPaths.IsEmpty());
	TestTrue(TEXT("A reader that takes the sweep reads the classes a reader that sweeps reads"), AsyncClassPaths == SynchronousClassPaths);
	TestTrue(TEXT("So does a second reader of the same program, which sweeps it"), SecondReaderClassPaths == SynchronousClassPaths);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAsyncCompileReportsErrorsTest, "System.VerseCodeModel.Compiler.AsyncReportsErrors", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAsyncCompileReportsErrorsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAsyncCompileTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("broken"), /*bBroken*/ true);
	const FRequest Request(Compiler);
	if (!TestTrue(TEXT("The compile completes"), PumpGameThreadUntil([&Request] { return Request.IsCompleted(); })))
	{
		return false;
	}

	if (!TestTrue(TEXT("The broken snippet fails to compile"), Request.GetProgram().IsValid() && !Request.GetProgram()->Succeeded()))
	{
		return false;
	}

	const TSharedPtr<IVerseCodeModelProgram> Synchronous = Compiler->Compile();
	const TConstArrayView<FVerseCodeModelDiagnostic> Expected = Synchronous->GetDiagnostics();
	const TConstArrayView<FVerseCodeModelDiagnostic> Reported = Request.GetProgram()->GetDiagnostics();
	if (!TestEqual(TEXT("The build thread reports what the game thread reports"), Reported.Num(), Expected.Num()))
	{
		return false;
	}

	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		TestEqual(TEXT("Same path"), Reported[Index].Path, Expected[Index].Path);
		TestEqual(TEXT("Same message"), Reported[Index].Message, Expected[Index].Message);
		TestEqual(TEXT("Same line"), Reported[Index].Line, Expected[Index].Line);
		TestEqual(TEXT("Same column"), Reported[Index].Column, Expected[Index].Column);
		TestTrue(TEXT("Same severity"), Reported[Index].bIsError == Expected[Index].bIsError);
	}
	TestTrue(TEXT("An error is among them"), Reported.ContainsByPredicate([](const FVerseCodeModelDiagnostic& Diagnostic) { return Diagnostic.bIsError; }));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAsyncCompileSideBySideTest, "System.VerseCodeModel.Compiler.AsyncBuildsSideBySide", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAsyncCompileSideBySideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAsyncCompileTestsPrivate;

	// A build starts as soon as its inputs are assembled, so two builds only run at the same time when the first outlasts
	// the assembling of the second's inputs. Over the native packages alone the assembling is short, and the filler
	// classes make the build long.
	const int32 NumFillerClasses = 20000;
	const EVerseCodeModelPackageMode PackageMode = EVerseCodeModelPackageMode::NativePackagesWithSnippets;

	for (int32 Round = 0; Round < 2; ++Round)
	{
		const TSharedRef<FVerseCodeModelCompiler> CompilerA = MakeSnippetCompiler(TEXT("a"), /*bBroken*/ false, NumFillerClasses, PackageMode);
		const TSharedRef<FVerseCodeModelCompiler> CompilerB = MakeSnippetCompiler(TEXT("b"), /*bBroken*/ false, NumFillerClasses, PackageMode);
		const TSharedRef<FVerseCodeModelCompiler> CompilerC = MakeSnippetCompiler(TEXT("c"), /*bBroken*/ false, NumFillerClasses, PackageMode);
		const TSharedRef<FVerseCodeModelCompiler> OnGameThread = MakeSnippetCompiler(TEXT("game_thread"), /*bBroken*/ false, NumFillerClasses, PackageMode);

		const FRequest RequestA(CompilerA);
		const FRequest RequestB(CompilerB);
		const FRequest RequestC(CompilerC);

		// What the game thread is free to do meanwhile: compile something else, and collect garbage.
		const TSharedPtr<IVerseCodeModelProgram> Synchronous = OnGameThread->Compile();
		TestTrue(TEXT("A compile on the game thread succeeds beside the builds in flight"), Synchronous.IsValid() && Synchronous->Succeeded());
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		const bool bCompleted = PumpGameThreadUntil(
			[&RequestA, &RequestB, &RequestC]
			{
				return RequestA.IsCompleted() && RequestB.IsCompleted() && RequestC.IsCompleted();
			});
		if (!TestTrue(TEXT("Every compile completes"), bCompleted))
		{
			return false;
		}

		for (const FRequest* Request : { &RequestA, &RequestB, &RequestC })
		{
			TestTrue(TEXT("Each snippet compiles"), Request->Succeeded());
			TestEqual(TEXT("With no diagnostics"), Request->GetProgram().IsValid() ? Request->GetProgram()->GetDiagnostics().Num() : INDEX_NONE, Synchronous->GetDiagnostics().Num());
			TestTrue(TEXT("Off the game thread"), Request->GetBuildThreadId() != 0 && Request->GetBuildThreadId() != GGameThreadId);
		}

		// What the test is for: without these it would pass on builds that merely took turns.
		const UE::VerseCodeModel::FCompiledProgram::FBuildRun BuildA = RequestA.GetBuildRun();
		const UE::VerseCodeModel::FCompiledProgram::FBuildRun BuildB = RequestB.GetBuildRun();
		const UE::VerseCodeModel::FCompiledProgram::FBuildRun BuildC = RequestC.GetBuildRun();
		const UE::VerseCodeModel::FCompiledProgram::FBuildRun GameThreadBuild = UE::VerseCodeModel::FCompiledProgram::Get(*Synchronous).GetBuildRun();
		TestTrue(TEXT("Two build threads ran at the same time"),
			RanAtTheSameTime(BuildA, BuildB) || RanAtTheSameTime(BuildB, BuildC) || RanAtTheSameTime(BuildA, BuildC));
		TestTrue(TEXT("A build thread ran while the game thread was building"),
			RanAtTheSameTime(BuildA, GameThreadBuild) || RanAtTheSameTime(BuildB, GameThreadBuild) || RanAtTheSameTime(BuildC, GameThreadBuild));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAsyncCompileRequestOrderTest, "System.VerseCodeModel.Compiler.AsyncRequestsWhileInFlight", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAsyncCompileRequestOrderTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAsyncCompileTestsPrivate;

	// A second request while a build is in flight gets a compile of its own, started once the first is over.
	{
		const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("queued"));
		const FRequest First(Compiler);
		const FRequest Second(Compiler);
		TestFalse(TEXT("Neither request is answered inside its call"), First.IsCompleted() || Second.IsCompleted());

		if (!TestTrue(TEXT("Both requests complete"), PumpGameThreadUntil([&First, &Second] { return First.IsCompleted() && Second.IsCompleted(); })))
		{
			return false;
		}

		TestTrue(TEXT("Both compile"), First.Succeeded() && Second.Succeeded());
		TestTrue(TEXT("The second request is answered by a later compile"), First.GetProgram() != Second.GetProgram());
		TestTrue(TEXT("The later compile's program is the current one"), Second.GetProgram() == Compiler->GetProgram().Pin());
		TestEqual(TEXT("The first completion is called once"), First.GetNumCalls(), 1);
		TestEqual(TEXT("The second completion is called once"), Second.GetNumCalls(), 1);
	}

	// A synchronous compile waits for the build in flight, then compiles on the game thread.
	{
		const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("overtaken"));
		const FRequest Request(Compiler);
		const TSharedPtr<IVerseCodeModelProgram> Synchronous = Compiler->Compile();

		TestTrue(TEXT("The build in flight is completed before the synchronous compile starts"), Request.IsCompleted() && Request.Succeeded());
		TestTrue(TEXT("The synchronous compile succeeds"), Synchronous.IsValid() && Synchronous->Succeeded());
		TestTrue(TEXT("It is a compile of its own"), Synchronous != Request.GetProgram());
		TestTrue(TEXT("Its program is the current one"), Synchronous == Compiler->GetProgram().Pin());

		// The build thread's notice is still queued for the game thread: it finds nothing left to do.
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		TestEqual(TEXT("The completion is called once"), Request.GetNumCalls(), 1);
		TestTrue(TEXT("The current program is unchanged"), Synchronous == Compiler->GetProgram().Pin());
	}

	// A request made by the completion of the build a synchronous compile sees through is answered by that compile: a
	// build of its own would run beside the compile and replace its program afterwards.
	{
		const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("requeued"));
		FVerseCodeModelCompiler* const CompilerPtr = &Compiler.Get();
		int32 NumFirstCalls = 0;
		int32 NumSecondCalls = 0;
		TSharedPtr<IVerseCodeModelProgram> SecondProgram;
		Compiler->CompileAsync(
			[CompilerPtr, &NumFirstCalls, &NumSecondCalls, &SecondProgram](TSharedPtr<IVerseCodeModelProgram>)
			{
				++NumFirstCalls;
				CompilerPtr->CompileAsync(
					[&NumSecondCalls, &SecondProgram](TSharedPtr<IVerseCodeModelProgram> Program)
					{
						++NumSecondCalls;
						SecondProgram = MoveTemp(Program);
					});
			});
		const TSharedPtr<IVerseCodeModelProgram> Synchronous = Compiler->Compile();

		TestEqual(TEXT("The build in flight is completed"), NumFirstCalls, 1);
		TestEqual(TEXT("The request its completion made is answered before the synchronous compile returns"), NumSecondCalls, 1);
		TestTrue(TEXT("By the synchronous compile"), SecondProgram.IsValid() && SecondProgram == Synchronous);
		TestTrue(TEXT("Whose program is the current one"), Synchronous == Compiler->GetProgram().Pin());

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		TestTrue(TEXT("No build was left running to replace it"), Synchronous == Compiler->GetProgram().Pin());
		TestEqual(TEXT("The request is answered once"), NumSecondCalls, 1);
	}

	// A caller that cannot go on without the result waits for it.
	{
		const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("waited_for"));
		const FRequest Request(Compiler);
		TestFalse(TEXT("The request returns before the compile is over"), Request.IsCompleted());

		Compiler->WaitForCompile();
		TestTrue(TEXT("The compile is over once the wait returns"), Request.IsCompleted() && Request.Succeeded());
		TestTrue(TEXT("Its program is the current one"), Request.GetProgram() == Compiler->GetProgram().Pin());
		TestTrue(TEXT("The build still ran off the game thread"), Request.GetBuildThreadId() != 0 && Request.GetBuildThreadId() != GGameThreadId);

		Compiler->WaitForCompile();
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		TestEqual(TEXT("With nothing in flight a wait does nothing, and the completion is called once"), Request.GetNumCalls(), 1);
	}

	// A compiler released with a build in flight waits for the build and calls nothing.
	{
		TSharedPtr<FVerseCodeModelCompiler> Compiler = MakeSnippetCompiler(TEXT("released"));
		const FRequest Request(Compiler.ToSharedRef());
		Compiler.Reset();

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		TestFalse(TEXT("The completion of a released compiler is not called"), Request.IsCompleted());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
