// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Containers/Array.h"
#include "Documents/VerseSourceDocumentCompileScheduler.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/VerseSourceDocumentTestUtils.h"

namespace VerseSourceDocumentCompileSchedulerTestsPrivate
{

/**
 * A scheduler whose compile only counts its calls: the schedule is what is tested. A compile is over inside the
 * call that starts it, unless bCompleteLater has the test end it with CompleteCompile.
 */
struct FSchedulerFixture
{
	explicit FSchedulerFixture(bool bInCompleteLater = false)
		: Scheduler(FVerseSourceDocumentCompileScheduler::FCompile::CreateLambda(
			[this](FVerseSourceDocumentCompileScheduler::FCompileCompleted OnCompleted)
			{
				++CompileNum;
				if (bCompleteLater)
				{
					PendingCompletion = MoveTemp(OnCompleted);
				}
				else
				{
					OnCompleted(TSharedPtr<IVerseCodeModelProgram>());
				}
			}))
		, bCompleteLater(bInCompleteLater)
	{
		Scheduler.OnCompiled().AddLambda(
			[this](const FVerseSourceDocumentCompileResult& Result)
			{
				Results.Add(Result);
			});
	}

	/** Ends the compile that is running. */
	void CompleteCompile()
	{
		const FVerseSourceDocumentCompileScheduler::FCompileCompleted Completion = MoveTemp(PendingCompletion);
		PendingCompletion = nullptr;
		Completion(TSharedPtr<IVerseCodeModelProgram>());
	}

	FVerseSourceDocumentCompileScheduler Scheduler;

	bool bCompleteLater = false;

	FVerseSourceDocumentCompileScheduler::FCompileCompleted PendingCompletion;

	int32 CompileNum = 0;

	TArray<FVerseSourceDocumentCompileResult> Results;
};

constexpr double Debounce = FVerseSourceDocumentCompileScheduler::DefaultDebounceSeconds;

} // namespace VerseSourceDocumentCompileSchedulerTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentCompileSchedulerDebounceTest, "System.VerseCodeModel.TextEditor.Scheduler.Debounce", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentCompileSchedulerDebounceTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentCompileSchedulerTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	FSchedulerFixture Fixture;
	FVerseSourceDocumentCompileScheduler& Scheduler = Fixture.Scheduler;

	Scheduler.NoteTextChanged(0.0);
	TestTrue(TEXT("A changed text waits to be compiled"), Scheduler.IsCompileWaiting());
	TestFalse(TEXT("It is not due during its pause"), Scheduler.IsCompileDueOrRunning());

	Scheduler.Tick(Debounce * 0.5);
	TestEqual(TEXT("Nothing is compiled during the pause"), Fixture.CompileNum, 0);

	// The tick that finds the pause over only marks the compile due: whoever shows an indicator has a frame to show it.
	Scheduler.Tick(Debounce);
	TestTrue(TEXT("The pause over, the compile is due"), Scheduler.IsCompileDueOrRunning());
	TestEqual(TEXT("And not run yet"), Fixture.CompileNum, 0);

	Scheduler.Tick(Debounce);
	TestEqual(TEXT("The next tick compiles"), Fixture.CompileNum, 1);
	TestFalse(TEXT("Nothing waits after the compile"), Scheduler.IsCompileWaiting() || Scheduler.IsCompileDueOrRunning());
	if (TestEqual(TEXT("The compile is broadcast"), Fixture.Results.Num(), 1))
	{
		TestEqual(TEXT("With the version of the text compiled"), Fixture.Results[0].TextVersion, 1u);
	}

	Scheduler.Tick(Debounce * 4.0);
	TestEqual(TEXT("A text is compiled once"), Fixture.CompileNum, 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentCompileSchedulerLatestWinsTest, "System.VerseCodeModel.TextEditor.Scheduler.LatestTextWins", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentCompileSchedulerLatestWinsTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentCompileSchedulerTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	FSchedulerFixture Fixture;
	FVerseSourceDocumentCompileScheduler& Scheduler = Fixture.Scheduler;

	// Typing goes on: each change starts the pause over.
	Scheduler.NoteTextChanged(0.0);
	Scheduler.NoteTextChanged(Debounce * 0.5);
	Scheduler.Tick(Debounce);
	TestFalse(TEXT("The pause is counted from the latest change"), Scheduler.IsCompileDueOrRunning());

	Scheduler.Tick(Debounce * 1.5);
	TestTrue(TEXT("Due"), Scheduler.IsCompileDueOrRunning());

	Scheduler.NoteTextChanged(Debounce * 1.5);
	TestFalse(TEXT("A change puts a due compile back in its pause"), Scheduler.IsCompileDueOrRunning());

	Scheduler.Tick(Debounce * 2.5);
	Scheduler.Tick(Debounce * 2.5);
	if (TestEqual(TEXT("One compile ran"), Fixture.CompileNum, 1))
	{
		TestEqual(TEXT("Of the latest text, whose version counts every change"), Fixture.Results[0].TextVersion, 3u);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentCompileSchedulerCompileNowTest, "System.VerseCodeModel.TextEditor.Scheduler.CompileNow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentCompileSchedulerCompileNowTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentCompileSchedulerTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	FSchedulerFixture Fixture;
	FVerseSourceDocumentCompileScheduler& Scheduler = Fixture.Scheduler;

	Scheduler.CompileNow();
	TestEqual(TEXT("Nothing is compiled before the text changes"), Fixture.CompileNum, 0);

	Scheduler.RequestCompile(0.0);
	TestFalse(TEXT("Nor asked to be compiled again before it was once"), Scheduler.IsCompileWaiting());

	Scheduler.NoteTextChanged(0.0);
	Scheduler.CompileNow();
	TestEqual(TEXT("A waiting text is compiled without its pause"), Fixture.CompileNum, 1);

	Scheduler.CompileNow();
	TestEqual(TEXT("Nothing waits, so nothing is compiled again"), Fixture.CompileNum, 1);

	// What the text is compiled against changed: the same text is due again.
	Scheduler.RequestCompile(1.0);
	TestTrue(TEXT("A requested compile waits"), Scheduler.IsCompileWaiting());
	Scheduler.CompileNow();
	if (TestEqual(TEXT("The text is compiled again"), Fixture.CompileNum, 2))
	{
		TestEqual(TEXT("Under the same version"), Fixture.Results[1].TextVersion, 1u);
	}

	Scheduler.RequestCompile(2.0);
	Scheduler.CancelCompile();
	TestFalse(TEXT("A cancelled compile no longer waits"), Scheduler.IsCompileWaiting());
	Scheduler.Tick(2.0 + Debounce);
	Scheduler.Tick(2.0 + Debounce);
	TestEqual(TEXT("And is not run"), Fixture.CompileNum, 2);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentCompileSchedulerRunningCompileTest, "System.VerseCodeModel.TextEditor.Scheduler.TextWaitsBehindARunningCompile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentCompileSchedulerRunningCompileTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentCompileSchedulerTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ true);

	FSchedulerFixture Fixture(/*bCompleteLater*/ true);
	FVerseSourceDocumentCompileScheduler& Scheduler = Fixture.Scheduler;

	Scheduler.NoteTextChanged(0.0);
	Scheduler.CompileNow();
	TestEqual(TEXT("The compile is started"), Fixture.CompileNum, 1);
	TestTrue(TEXT("And running until its owner says it is over"), Scheduler.IsCompileRunning() && Scheduler.IsCompileDueOrRunning());
	TestFalse(TEXT("Nothing waits behind it"), Scheduler.IsCompileWaiting());
	TestEqual(TEXT("Nothing is broadcast before it is over"), Fixture.Results.Num(), 0);

	// Typing goes on while the compile runs.
	Scheduler.NoteTextChanged(1.0);
	TestTrue(TEXT("Text changed meanwhile waits"), Scheduler.IsCompileWaiting());
	Scheduler.Tick(1.0 + Debounce);
	Scheduler.Tick(1.0 + Debounce);
	TestEqual(TEXT("Its pause over, it is not compiled while the other compile runs"), Fixture.CompileNum, 1);
	Scheduler.CompileNow();
	TestEqual(TEXT("Not even when asked to be compiled now"), Fixture.CompileNum, 1);

	Fixture.CompleteCompile();
	TestFalse(TEXT("The compile is over"), Scheduler.IsCompileRunning());
	if (TestEqual(TEXT("And broadcast"), Fixture.Results.Num(), 1))
	{
		TestEqual(TEXT("With the version of the text it was started with"), Fixture.Results[0].TextVersion, 1u);
	}
	TestTrue(TEXT("The later text is still due"), Scheduler.IsCompileWaiting() && Scheduler.IsCompileDueOrRunning());

	Scheduler.Tick(1.0 + Debounce);
	TestEqual(TEXT("The next tick starts its compile"), Fixture.CompileNum, 2);
	Fixture.CompleteCompile();
	if (TestEqual(TEXT("Which is broadcast in its turn"), Fixture.Results.Num(), 2))
	{
		TestEqual(TEXT("With the later version"), Fixture.Results[1].TextVersion, 2u);
	}
	TestFalse(TEXT("Nothing waits or runs any more"), Scheduler.IsCompileWaiting() || Scheduler.IsCompileDueOrRunning());

	// A waiting compile that is cancelled while another runs is not started once that one is over.
	Scheduler.NoteTextChanged(2.0);
	Scheduler.CompileNow();
	Scheduler.NoteTextChanged(3.0);
	Scheduler.CancelCompile();
	Fixture.CompleteCompile();
	Scheduler.Tick(3.0 + Debounce);
	Scheduler.Tick(3.0 + Debounce);
	TestEqual(TEXT("A cancelled compile is not run after the running one"), Fixture.CompileNum, 3);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseSourceDocumentCompileSchedulerOffTest, "System.VerseCodeModel.TextEditor.Scheduler.OffByDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseSourceDocumentCompileSchedulerOffTest::RunTest(const FString& Parameters)
{
	using namespace VerseSourceDocumentCompileSchedulerTestsPrivate;

	const UE::VerseCodeModelTextEditor::Tests::FScopedCompileAsYouType CompileAsYouType(/*bEnabled*/ false);
	TestNotNull(TEXT("The console variable exists"), CompileAsYouType.Variable);
	TestFalse(TEXT("Off, compiles are not enabled"), FVerseSourceDocumentCompileScheduler::IsEnabled());

	FSchedulerFixture Fixture;
	FVerseSourceDocumentCompileScheduler& Scheduler = Fixture.Scheduler;

	Scheduler.NoteTextChanged(0.0);
	TestFalse(TEXT("A change makes no compile due"), Scheduler.IsCompileWaiting() || Scheduler.IsCompileDueOrRunning());
	TestEqual(TEXT("The change is still counted"), Scheduler.GetLatestTextVersion(), 1u);

	Scheduler.Tick(Debounce);
	Scheduler.Tick(Debounce);
	Scheduler.CompileNow();
	TestEqual(TEXT("Nothing is compiled"), Fixture.CompileNum, 0);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
