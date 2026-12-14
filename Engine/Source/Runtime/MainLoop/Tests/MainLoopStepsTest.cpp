// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "MainLoop.h"


#include "Async/ManualResetEvent.h"
#include "Async/Mutex.h"
#include "Async/TaskGraphInterfaces.h"
#include "Async/UniqueLock.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "Misc/Char.h"
#include "Misc/MonotonicTime.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"

#include "TestHarness.h"
#include "Tests/EnsureScope.h"

#include <type_traits>
// MainLoop depends on Core only, so leave out the tables whose functions need other modules
#define UE_MAINLOOP_COREUOBJECT_STEPS 0
#define UE_MAINLOOP_PROJECT_STEPS 0
#define UE_MAINLOOP_APPLICATION_STEPS 0
#include "MainLoopSteps.inl"

namespace UE::MainLoop
{

namespace
{

inline constexpr FStepId A("A");
inline constexpr FStepId B("B");
inline constexpr FStepId C("C");
inline constexpr FStepId D("D");
inline constexpr FStepId E("E");
inline constexpr FStepId Missing("Missing");
inline constexpr FStepId Recorder("Recorder");
inline constexpr FStepId Events("Events");

// Each test has its own context and loop. Steps append a character to the recorder they find in the context:
// upper case for init, lower case for exit, digits for update.
struct FTestLoop
{
	FContext Context;
	UE::FMutex Mutex;
	FString Ran;
	const uint32 Thread = FPlatformTLS::GetCurrentThreadId();
	// Last, because its destructor runs exit steps.
	FLoop Loop{ Context };

	FTestLoop()
	{
		Context.Set(Recorder, this);
	}
};

template <TCHAR Char>
void Ran(FContext& Context)
{
	FTestLoop& Test = *Context.Find<FTestLoop>(Recorder);
	UE::TUniqueLock Lock(Test.Mutex);
	Test.Ran.AppendChar(Char);
}

void RanAndRequestExit(FContext& Context)
{
	Ran<TEXT('X')>(Context);
	Context.RequestExit(TEXT("Failed"), 3);
}

// Records when the context destroys it.
struct FPublished
{
	FTestLoop& Test;
	TCHAR Char;
	~FPublished() { Test.Ran.AppendChar(Char); }
};

void PublishA(FContext& Context)
{
	Context.Add<FPublished>(A, *Context.Find<FTestLoop>(Recorder), TEXT('x'));
}

void PublishB(FContext& Context)
{
	Context.Add<FPublished>(B, *Context.Find<FTestLoop>(Recorder), TEXT('y'));
}

struct FTestEvents
{
	UE::FManualResetEvent First;
	UE::FManualResetEvent Second;
	std::atomic<int32> NumSeen = 0;
	const UE::FMonotonicTimeSpan Timeout = UE::FMonotonicTimeSpan::FromSeconds(10.0);
};

void NotifyFirstWaitForSecond(FContext& Context)
{
	FTestEvents& Test = *Context.Find<FTestEvents>(Events);
	Test.First.Notify();
	Test.NumSeen += Test.Second.WaitFor(Test.Timeout);
}

void NotifySecondWaitForFirst(FContext& Context)
{
	FTestEvents& Test = *Context.Find<FTestEvents>(Events);
	Test.Second.Notify();
	Test.NumSeen += Test.First.WaitFor(Test.Timeout);
}

void AutoStepFunction(FContext& Context)
{
	Ran<TEXT('S')>(Context);
}

// Upper case on the thread of the test, lower case on any other.
template <TCHAR Char>
void RanOnThread(FContext& Context)
{
	FTestLoop& Test = *Context.Find<FTestLoop>(Recorder);
	UE::TUniqueLock Lock(Test.Mutex);
	Test.Ran.AppendChar(Test.Thread == FPlatformTLS::GetCurrentThreadId() ? Char : FChar::ToLower(Char));
}

void RanAndAddBeforeC(FContext& Context)
{
	Ran<TEXT('A')>(Context);
	Context.GetLoop().Add({ .Id = B, .Function = Ran<TEXT('B')>, .Before = { C } });
}

void RanAndRequireC(FContext& Context)
{
	Ran<TEXT('E')>(Context);
	Context.GetLoop().Require({ C });
}

void AddNotifySecondWaitForFirst(FContext& Context)
{
	Context.GetLoop().Add({ .Id = C, .Function = NotifySecondWaitForFirst });
}

void NotifyFirstWaitForSecondAndRan(FContext& Context)
{
	NotifyFirstWaitForSecond(Context);
	Ran<TEXT('A')>(Context);
}

void WaitForFirstRequestExitNotifySecond(FContext& Context)
{
	FTestEvents& Test = *Context.Find<FTestEvents>(Events);
	Test.NumSeen += Test.First.WaitFor(Test.Timeout);
	RanAndRequestExit(Context);
	Test.Second.Notify();
}

void RanAndRegisterStep(FContext& Context)
{
	Ran<TEXT('A')>(Context);
	Context.Add<FAutoStep>(B, FStep{ .Id = B, .Function = Ran<TEXT('B')> }, nullptr);
}

void RanAndAddStep(FContext& Context)
{
	Ran<TEXT('A')>(Context);
	// The ensure handler is per thread, so the step counts its own refusals.
	FEnsureScope Ensures;
	Context.GetLoop().Add({ .Id = B, .Function = Ran<TEXT('B')> });
	Context.GetLoop().Require({ B });
	for (int32 Index = 0; Index < Ensures.GetCount(); ++Index)
	{
		Ran<TEXT('!')>(Context);
	}
}

void RanAndAddUpdateOnce(FContext& Context)
{
	Ran<TEXT('1')>(Context);
	if (Context.Find<FTestLoop>(Recorder)->Ran == TEXT("1"))
	{
		Context.GetLoop().Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')> });
	}
}

void WaitForFirstAndRan(FContext& Context)
{
	FTestEvents& Test = *Context.Find<FTestEvents>(Events);
	Test.NumSeen += Test.First.WaitFor(Test.Timeout);
	RanOnThread<TEXT('B')>(Context);
}

void RanAndNotifyFirst(FContext& Context)
{
	RanOnThread<TEXT('E')>(Context);
	Context.Find<FTestEvents>(Events)->First.Notify();
}

// A device brought up in four steps, the middle two off the loop thread, and a step that has nothing to do with it.
void AddDeviceSteps(FLoop& Loop, void (*ChooseAdapter)(FContext&))
{
	Loop.Add({ .Id = A, .Function = RanOnThread<TEXT('A')> });
	Loop.Add({ .Id = B, .Function = ChooseAdapter, .Requires = { A }, .bThreadSafe = true });
	Loop.Add({ .Id = C, .Function = RanOnThread<TEXT('C')>, .Requires = { B }, .bThreadSafe = true });
	Loop.Add({ .Id = D, .Function = RanOnThread<TEXT('D')>, .Requires = { C } });
	Loop.Add({ .Id = E, .Function = RanAndNotifyFirst });
}

bool Never(const FContext&)
{
	return false;
}

// Upper case on the thread of the test, lower case on any other.
template <TCHAR Char>
bool NeverAndAskedOnThread(const FContext& Context)
{
	FTestLoop& Test = *Context.Find<FTestLoop>(Recorder);
	UE::TUniqueLock Lock(Test.Mutex);
	Test.Ran.AppendChar(Test.Thread == FPlatformTLS::GetCurrentThreadId() ? Char : FChar::ToLower(Char));
	return false;
}

bool AskedAfterA(const FContext& Context)
{
	FTestLoop& Test = *Context.Find<FTestLoop>(Recorder);
	const bool bAfterA = Test.Ran.Contains(TEXT("A"));
	Test.Ran.AppendChar(bAfterA ? TEXT('Y') : TEXT('N'));
	return bAfterA;
}

} // namespace

TEST_CASE("MainLoop::Steps::Condition", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	SECTION("A step whose condition is false is skipped once what it requires has run, and what requires it runs")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Condition = NeverAndAskedOnThread<TEXT('N')>, .Requires = { A } });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { B } });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("ANC"));
		TStringBuilder<512> Plan;
		Loop.DumpPlan(Plan);
		CHECK(FStringView(Plan).Contains(TEXTVIEW("skipped")));
	}

	SECTION("Skipped update and exit steps are not called, nor are the ones of a skipped init step")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Condition = Never });
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Condition = Never });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')>, .Condition = Never });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Update();
		TStringBuilder<1024> Plan;
		Loop.DumpPlan(Plan);
		CHECK(FStringView(Plan).Contains(TEXTVIEW("skipped")));
		Loop.Exit();
		CHECK(Test.Ran == TEXT("A11a"));
	}

	SECTION("An update condition is asked at the first update, not while init runs and changes the plan")
	{
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('1')>, .Condition = AskedAfterA });
		Loop.Add({ .Id = A, .Function = RanAndAddBeforeC });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AB"));
		Loop.Update();
		Loop.Update();
		CHECK(Test.Ran == TEXT("ABY11"));
	}

	SECTION("The condition of a thread safe step is asked in its task")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Condition = NeverAndAskedOnThread<TEXT('N')>, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { A } });
		CHECK(Loop.Init());
		CHECK(Test.Ran == (FPlatformProcess::SupportsMultithreading() ? TEXT("nB") : TEXT("NB")));
	}
}

TEST_CASE("MainLoop::Steps::UpdateAndExitFollowThePlan", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	SECTION("Update steps run in the order they were added, whichever table they came from")
	{
		const FStep Frame[] =
		{
			{ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> },
			{ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')> },
		};
		Loop.Add(Frame);
		Loop.Add({ .Id = D, .Function = Ran<TEXT('D')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Requires = { D } });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Update();
		CHECK(Test.Ran == TEXT("D123123"));
	}

	SECTION("A step added between updates runs from the next update")
	{
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .Before = { A } });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Update();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("121b"));
	}

	SECTION("A step added by an update step runs from the next update")
	{
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = RanAndAddUpdateOnce });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Update();
		Loop.Update();
		CHECK(Test.Ran == TEXT("11212"));
	}

	SECTION("After a change that does not resolve, update does nothing and exit runs what did resolve")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .Requires = { Missing } });
		Loop.Update();
		Loop.Update();
		CHECK(Test.Context.GetExitCode() == 1);
		Loop.Exit();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("A1a"));
	}
}

TEST_CASE("MainLoop::Steps::Order", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	SECTION("Steps without dependencies run in the order they are added")
	{
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("BAC"));
	}

	SECTION("Requires and After run a step later, Before runs it earlier")
	{
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { A }, .After = { B } });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Before = { A } });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("BAC"));
	}

	SECTION("After and Before a step that is not there are ignored")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .After = { Missing }, .Before = { Missing } });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("A"));
	}

	SECTION("A requested step pulls in what it requires and nothing else")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { A } });
		Loop.Require({ C });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AC"));
	}

	SECTION("A group has no function and pulls in what it requires")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = D, .Requires = { C, A } });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')>, .Requires = { D } });
		Loop.Require({ D });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AC"));
		TStringBuilder<512> Plan;
		Loop.DumpPlan(Plan);
		CHECK(FStringView(Plan).Contains(TEXT("group")));
		Loop.Exit();
		CHECK(Test.Ran == TEXT("ACc"));
	}

	SECTION("A group can require a group")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = D, .Requires = { A } });
		Loop.Add({ .Id = E, .Requires = { C, D } });
		Loop.Add({ .Id = Missing, .Function = Ran<TEXT('M')>, .Requires = { E } });
		Loop.Require({ Missing });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("ACM"));
	}

	SECTION("Init runs in stages when more is required between the calls")
	{
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { A } });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Require({ A });
		CHECK(Loop.Init());
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("A"));
		Loop.Require({ C });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AC"));
		Loop.Require({ B });
		CHECK(Loop.Init());
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("ACB"));
	}

	SECTION("Update and exit only run steps that are initialized, or that have no init step")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .After = { A } });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Before = { A } });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Require({ A });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Update();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("A3131a"));
	}

	SECTION("An update or exit step is not run until the init of what it requires has run")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Requires = { B } });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')>, .Requires = { B } });
		Loop.Require({ A });
		CHECK(Loop.Init());
		Loop.Update();
		CHECK(Test.Ran == TEXT("A"));

		SECTION("And exit skips it")
		{
			Loop.Exit();
			CHECK(Test.Ran == TEXT("A"));
		}

		SECTION("And it runs once that init has run")
		{
			Loop.Require({ B });
			CHECK(Loop.Init());
			Loop.Update();
			Loop.Exit();
			CHECK(Test.Ran == TEXT("AB3c"));
		}
	}

	SECTION("Requesting a step that only updates pulls in the init of what it requires")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Requires = { B } });
		Loop.Require({ C });
		CHECK(Loop.Init());
		Loop.Update();
		CHECK(Test.Ran == TEXT("B3"));
	}

	SECTION("A begin and end pair is two update steps where the end requires the begin")
	{
		Loop.Add({ .Id = D, .Function = Ran<TEXT('D')> });
		const FStep Frame[] =
		{
			{ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .Requires = { A } },
			{ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')>, .Requires = { D } },
		};
		const FStep Other[] =
		{
			{ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .After = { A }, .Before = { B } },
		};
		Loop.Add(Frame);
		Loop.Add(Other);

		SECTION("Steps of another table sort between them")
		{
			CHECK(Loop.Init());
			Loop.Update();
			CHECK(Test.Ran == TEXT("D132"));
		}

		SECTION("The end drops out of the plan with the begin")
		{
			Loop.Require({ C });
			CHECK(Loop.Init());
			Loop.Update();
			CHECK(Test.Ran == TEXT("3"));
		}

		SECTION("The end is skipped while the begin is")
		{
			Loop.Update();
			CHECK(Test.Ran == TEXT("3"));
		}
	}

	SECTION("An exit step runs before the exit of what it requires")
	{
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')>, .Requires = { A } });
		CHECK(Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("BAba"));
	}

	SECTION("Exit runs in reverse init order after the exit steps that have no init step")
	{
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .After = { B } });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		Loop.Add({ .Id = Missing, .Phase = EPhase::Exit, .Function = Ran<TEXT('m')> });
		CHECK(Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("BCAmacb"));

		SECTION("And the loop can run again")
		{
			CHECK(Loop.Init());
			Loop.Exit();
			CHECK(Test.Ran == TEXT("BCAmacbBCAmacb"));
		}
	}

	SECTION("An exit step can declare its own order")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')>, .Before = { C } });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		CHECK(Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("ABCacb"));
	}

	SECTION("A step that requests exit stops init, and exit only undoes what started")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = RanAndRequestExit });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		CHECK(!Loop.Init());
		CHECK(Test.Context.IsExitRequested());
		CHECK(FStringView(Test.Context.GetExitReason()) == TEXTVIEW("Failed"));
		CHECK(Test.Context.GetExitCode() == 3);
		CHECK(!Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("AXba"));
	}

	SECTION("When the first step requests exit, no exit step of a later step runs")
	{
		Loop.Add({ .Id = A, .Function = RanAndRequestExit });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')>, .Requires = { B } });
		CHECK(!Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("X"));
	}

	SECTION("A last init step can do the work of the program and request exit with its result")
	{
		Loop.Add({ .Id = B, .Function = RanAndRequestExit, .After = { A } });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')> });
		if (!Loop.Init())
		{
			Loop.Exit();
		}
		CHECK(Test.Ran == TEXT("AXa"));
		CHECK(Test.Context.GetExitCode() == 3);
	}

	SECTION("Exit releases what was published since init, so steps that publish can run again")
	{
		Loop.Add({ .Id = A, .Function = PublishA });
		Loop.Add({ .Id = B, .Function = PublishB, .After = { A } });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		for (int32 Round = 0; Round < 2; ++Round)
		{
			CHECK(Loop.Init());
			CHECK(Test.Context.Find<FPublished>(A) != nullptr);
			Loop.Exit();
			CHECK(Test.Context.Find<FPublished>(A) == nullptr);
			// What was published before init stays.
			CHECK(Test.Context.Find<FTestLoop>(Recorder) == &Test);
		}
		// After the exit steps, in reverse order of creation.
		CHECK(Test.Ran == TEXT("ayxayx"));
	}

	SECTION("An exit request stays after exit and is gone at the next init")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		CHECK(Loop.Init());
		Test.Context.RequestExit(TEXT("Done"), 2);
		Loop.Exit();
		CHECK(Test.Context.GetExitCode() == 2);
		CHECK(Loop.Init());
		CHECK(!Test.Context.IsExitRequested());
		CHECK(Test.Context.GetExitCode() == 0);
	}

	SECTION("A loop that failed to resolve stays failed after exit")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		CHECK(Loop.Init());
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { Missing } });
		CHECK(!Loop.Init());
		Loop.Exit();
		CHECK(!Loop.Init());
		CHECK(Test.Context.GetExitCode() == 1);
		CHECK(Test.Ran == TEXT("A"));
	}

	SECTION("A loop that failed exits once, and what is published after stays")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Requires = { Missing } });
		CHECK(!Loop.Init());
		Loop.Exit();
		Test.Context.Add<int32>(B, 1);
		Loop.Exit();
		CHECK(Test.Context.Find<int32>(B) != nullptr);
	}

	SECTION("A loop that failed without an init releases nothing")
	{
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')>, .Requires = { Missing } });
		Loop.Update();
		Loop.Exit();
		CHECK(Test.Context.Find<FTestLoop>(Recorder) == &Test);
		CHECK(Test.Ran.IsEmpty());
	}
}

TEST_CASE("MainLoop::Steps::Validation", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	SECTION("Requiring a step that is not added")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Requires = { Missing } });
	}

	SECTION("The same id twice in a phase")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
	}

	SECTION("A cycle")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .After = { B } });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .After = { C } });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .After = { A }, .Before = { B } });
	}

	SECTION("A step that requires itself")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Requires = { A } });
	}

	SECTION("A step ordered after itself")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .After = { A } });
	}

	SECTION("An exit step ordered before itself")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')>, .Before = { A } });
	}

	SECTION("A step that puts the end of the frame before its begin")
	{
		const FStep Frame[] =
		{
			{ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> },
			{ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .After = { A } },
		};
		Loop.Add(Frame);
		Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .After = { B }, .Before = { A } });
	}

	SECTION("A cycle in exit is found by init")
	{
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')>, .After = { B } });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')>, .After = { A } });
	}

	CHECK(!Loop.Init());
	Loop.Update();
	Loop.Exit();
	CHECK(Test.Ran.IsEmpty());
}

static_assert(!std::is_copy_constructible_v<FLoop> && !std::is_copy_assignable_v<FLoop>);
static_assert(FStepId("A") == FStepId("A") && !(FStepId("A") == FStepId("B")) && FStepId() == FStepId());

TEST_CASE("MainLoop::Steps::NamesWithTheSameHashAreTwoIds", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	FStepId Collision("Collision");
	Collision.Hash = A.Hash;
	CHECK(!(Collision == A));

	Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
	Loop.Add({ .Id = Collision, .Function = Ran<TEXT('C')>, .Requires = { A } });
	Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
	Loop.Add({ .Id = Collision, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });

	int32 First = 1;
	int32 Second = 2;
	Test.Context.Set(A, &First);
	Test.Context.Set(Collision, &Second);
	CHECK(Test.Context.Find<int32>(A) == &First);
	CHECK(Test.Context.Find<int32>(Collision) == &Second);

	CHECK(Loop.Init());
	Loop.Exit();
	CHECK(Test.Ran == TEXT("ACca"));
}

TEST_CASE("MainLoop::Steps::HostProvidesAnId", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;

	Loop.Add({ .Id = A });
	Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { A } });

	CHECK(Loop.Init());
	CHECK(Test.Ran == TEXT("B"));
}

TEST_CASE("MainLoop::Steps::CoreFrameOrder", "[MainLoop][Smoke]")
{
	bool bEndsAfterBegin = false;
	for (const FStep& Step : GetCoreSteps())
	{
		if (Step.Phase == EPhase::Update && Step.Id == Steps::EndFrame)
		{
			for (FStepId After : Step.After)
			{
				bEndsAfterBegin |= After == Steps::BeginFrame;
			}
		}
	}
	CHECK(bEndsAfterBegin);
}

TEST_CASE("MainLoop::Steps::FailsOnce", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;
	Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Requires = { Missing } });
	CHECK(!Loop.Init());
	CHECK(Test.Context.GetExitCode() == 1);
	Loop.Update();
	Loop.Add({ .Id = Missing, .Function = Ran<TEXT('M')> });
	CHECK(!Loop.Init());
	CHECK(Test.Ran.IsEmpty());
}

TEST_CASE("MainLoop::Steps::OnlyPlannedStepsAreValidated", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;
	Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
	Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { Missing } });
	Loop.Add({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Requires = { B } });

	SECTION("A step that is not planned can require an id that is not added")
	{
		Loop.Require({ A });
		CHECK(Loop.Init());
		Loop.Update();
		CHECK(Test.Ran == TEXT("A"));
	}

	SECTION("A planned step cannot")
	{
		Loop.Require({ C });
		CHECK(!Loop.Init());
		CHECK(Test.Ran.IsEmpty());
	}
}

TEST_CASE("MainLoop::Steps::DestructorExits", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	{
		FLoop Loop(Test.Context);
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });

		SECTION("When init has run")
		{
			CHECK(Loop.Init());
		}

		SECTION("Once")
		{
			CHECK(Loop.Init());
			Loop.Exit();
		}
	}
	CHECK(Test.Ran == TEXT("Aa"));
}

TEST_CASE("MainLoop::Steps::RequestedStepMustBeAdded", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
	Test.Loop.Require({ A, Missing });
	CHECK(!Test.Loop.Init());
	CHECK(Test.Ran.IsEmpty());
}

// Without workers every step runs on the loop thread, so nothing can overlap.
TEST_CASE("MainLoop::Steps::ThreadSafe", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;
	FTestEvents TestEvents;
	Test.Context.Set(Events, &TestEvents);
	const bool bHasWorkers = FPlatformProcess::SupportsMultithreading() && FTaskGraphInterface::IsRunning();

	if (bHasWorkers) SECTION("Thread safe steps overlap")
	{
		Loop.Add({ .Id = A, .Function = NotifyFirstWaitForSecond, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = NotifySecondWaitForFirst, .bThreadSafe = true });
		CHECK(Loop.Init());
		CHECK(TestEvents.NumSeen == 2);
	}

	if (bHasWorkers) SECTION("A thread safe step runs while the loop thread runs the next step")
	{
		Loop.Add({ .Id = A, .Function = NotifyFirstWaitForSecond, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = NotifySecondWaitForFirst });
		CHECK(Loop.Init());
		CHECK(TestEvents.NumSeen == 2);
	}

	SECTION("Steps wait for the thread safe steps they depend on")
	{
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .After = { B } });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .After = { A }, .bThreadSafe = true });
		Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .bThreadSafe = true });
		Loop.Add({ .Id = A, .Phase = EPhase::Update, .Function = Ran<TEXT('1')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')>, .After = { A } });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		CHECK(Loop.Init());
		Loop.Update();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("ABC12cba"));
	}

	if (bHasWorkers) SECTION("A thread safe step does not wait for an unrelated step that is earlier in the plan")
	{
		Loop.Add({ .Id = A, .Function = NotifyFirstWaitForSecond });
		Loop.Add({ .Id = B, .Function = NotifySecondWaitForFirst, .bThreadSafe = true });
		CHECK(Loop.Init());
		CHECK(TestEvents.NumSeen == 2);
	}

	if (bHasWorkers) SECTION("A step can add steps while thread safe steps run")
	{
		Loop.Add({ .Id = A, .Function = NotifyFirstWaitForSecond, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = AddNotifySecondWaitForFirst });
		CHECK(Loop.Init());
		CHECK(TestEvents.NumSeen == 2);
	}

	if (bHasWorkers) SECTION("An exit request joins what runs, starts nothing more and exit undoes what completed")
	{
		Loop.Add({ .Id = A, .Function = NotifyFirstWaitForSecondAndRan, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = WaitForFirstRequestExitNotifySecond });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = D, .Function = Ran<TEXT('D')>, .After = { A }, .bThreadSafe = true });
		Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		Loop.Add({ .Id = D, .Phase = EPhase::Exit, .Function = Ran<TEXT('d')> });
		CHECK(!Loop.Init());
		Loop.Exit();
		CHECK(TestEvents.NumSeen == 2);
		CHECK(Test.Ran == TEXT("XAba"));
	}

	if (bHasWorkers) SECTION("A step registered by a thread safe step runs, also when that step is the last to finish")
	{
		Loop.AddRegistered();
		Loop.Add({ .Id = A, .Function = RanAndRegisterStep, .bThreadSafe = true });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AB"));
	}

	if (bHasWorkers) SECTION("A thread safe step cannot add or require steps")
	{
		Loop.Add({ .Id = A, .Function = RanAndAddStep, .bThreadSafe = true });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("A!!"));
	}

	// The task of B only ends once E has run, and E is behind D in the plan, which waits for B and C.
	if (bHasWorkers) SECTION("The loop thread runs a later step while the steps before it wait for tasks")
	{
		AddDeviceSteps(Loop, WaitForFirstAndRan);
		CHECK(Loop.Init());
		CHECK(TestEvents.NumSeen == 1);
		CHECK(Test.Ran == TEXT("AEbcD"));
	}

	SECTION("-MainLoopSerial runs the same steps in plan order")
	{
		Test.Context.CommandLine = TEXT("-MainLoopSerial");
		AddDeviceSteps(Loop, RanOnThread<TEXT('B')>);
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("ABCDE"));
	}

	SECTION("-MainLoopSerial runs every step on the loop thread in plan order")
	{
		Test.Context.CommandLine = TEXT("-MainLoopSerial");
		Loop.Add({ .Id = C, .Function = RanOnThread<TEXT('C')>, .After = { B }, .bThreadSafe = true });
		Loop.Add({ .Id = A, .Function = RanOnThread<TEXT('A')>, .bThreadSafe = true });
		Loop.Add({ .Id = B, .Function = RanOnThread<TEXT('B')>, .bThreadSafe = true });
		Loop.Add({ .Id = D, .Requires = { A, C } });
		CHECK(Loop.Init());
		// Add order, with B pulled ahead of C.
		CHECK(Test.Ran == TEXT("BCA"));
	}
}

TEST_CASE("MainLoop::Steps::Incremental", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	FLoop& Loop = Test.Loop;
	Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .After = { D } });
	Loop.Add({ .Id = A, .Phase = EPhase::Exit, .Function = Ran<TEXT('a')> });

	SECTION("A step added after init has started runs in the next init and exits in reverse order")
	{
		CHECK(Loop.Init());
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { A } });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Update, .Function = Ran<TEXT('2')> });

		TStringBuilder<512> Plan;
		Loop.DumpPlan(Plan);
		CHECK(FStringView(Plan).Contains(TEXTVIEW("ran")));
		CHECK(!FStringView(Plan).Contains(TEXTVIEW("late")));

		CHECK(Loop.Init());
		Loop.Update();
		Plan.Reset();
		Loop.DumpPlan(Plan);
		CHECK(FStringView(Plan).Contains(TEXTVIEW("late")));
		Loop.Exit();
		CHECK(Test.Ran == TEXT("AB2ba"));
	}

	SECTION("A running step adds steps, which sort in among the steps that have not run")
	{
		Loop.Add({ .Id = E, .Function = RanAndAddBeforeC });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("AABC"));
	}

	SECTION("A running step requires a step, which runs in the same init")
	{
		Loop.Add({ .Id = E, .Function = RanAndRequireC });
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Require({ E });
		CHECK(Loop.Init());
		CHECK(Test.Ran == TEXT("EC"));
	}

	SECTION("Exit is in reverse run order after staged inits")
	{
		Loop.Add({ .Id = B, .Function = Ran<TEXT('B')> });
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')> });
		Loop.Require({ A, C });
		CHECK(Loop.Init());
		Loop.Add({ .Id = E, .Function = Ran<TEXT('E')>, .Before = { B } });
		Loop.Add({ .Id = E, .Phase = EPhase::Exit, .Function = Ran<TEXT('e')> });
		Loop.Require({ B, E });
		CHECK(Loop.Init());
		Loop.Exit();
		CHECK(Test.Ran == TEXT("ACEBbeca"));
	}

	SECTION("Exit runs nothing before init and nothing the second time")
	{
		Loop.Add({ .Id = B, .Phase = EPhase::Exit, .Function = Ran<TEXT('b')> });
		Loop.Exit();
		CHECK(Test.Ran.IsEmpty());
		CHECK(Loop.Init());
		Loop.Exit();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("Aba"));
	}

	SECTION("A late step that is ordered before a step that has run does not resolve")
	{
		CHECK(Loop.Init());

		SECTION("By its own order")
		{
			Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Before = { A } });
		}

		SECTION("By the order of the step that has run")
		{
			Loop.Add({ .Id = D, .Function = Ran<TEXT('D')> });
		}

		SECTION("And neither does a cycle of late steps")
		{
			Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .After = { C } });
			Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .After = { B } });
		}

		CHECK(!Loop.Init());
		CHECK(Test.Context.GetExitCode() == 1);
		Loop.Update();
		Loop.Exit();
		CHECK(Test.Ran == TEXT("Aa"));
	}
}

TEST_CASE("MainLoop::Steps::Context", "[MainLoop][Smoke]")
{
	SECTION("Command line")
	{
		FContext Context(TEXTVIEW("-First -Second=2"));
		int32 Second = 0;
		CHECK(Context.HasParam(TEXT("First")));
		CHECK(!Context.HasParam(TEXT("Second")));
		CHECK(Context.GetValue(TEXT("Second="), Second));
		CHECK(Second == 2);
	}

	SECTION("The first exit request wins")
	{
		FContext Context;
		CHECK(!Context.IsExitRequested());
		Context.RequestExit(TEXT("First"), 1);
		Context.RequestExit(TEXT("Second"), 2);
		CHECK(FStringView(Context.GetExitReason()) == TEXTVIEW("First"));
		CHECK(Context.GetExitCode() == 1);
	}

	SECTION("Objects")
	{
		struct FCounted
		{
			FString& Destroyed;
			TCHAR Char;
			~FCounted() { Destroyed.AppendChar(Char); }
		};

		FString Destroyed;
		int32 NotOwned = 1;
		{
			FContext Context;
			CHECK(Context.Find<int32>(A) == nullptr);
			Context.Set(A, &NotOwned);
			CHECK(Context.Find<int32>(A) == &NotOwned);

			FCounted& First = Context.Add<FCounted>(B, Destroyed, TEXT('1'));
			CHECK(Context.Find<FCounted>(B) == &First);
			Context.Add<FCounted>(C, Destroyed, TEXT('2'));
			Context.Add<FCounted>(D, Destroyed, TEXT('3'));
			// Published objects stay where they are until the context goes.
			CHECK(Context.Find<FCounted>(B) == &First);
			CHECK(Destroyed.IsEmpty());
		}
		// Owned objects go in reverse order of creation.
		CHECK(Destroyed == TEXT("321"));
		CHECK(NotOwned == 1);
	}
}

TEST_CASE("MainLoop::Steps::AutoStepAndPlan", "[MainLoop][Smoke]")
{
	FTestLoop Test;
	{
		FAutoStep AutoStep({ .Id = FStepId("MainLoopStepsTest.Auto"), .Function = AutoStepFunction, .After = { A } }, nullptr);
		Test.Loop.AddRegistered();
	}
	Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
	// Registered steps take part without being required.
	Test.Loop.Require({ A });
	CHECK(Test.Loop.Init());
	CHECK(Test.Ran == TEXT("AS"));

	// A step registered after init is taken once.
	{
		FAutoStep LateStep({ .Id = FStepId("MainLoopStepsTest.Late"), .Function = Ran<TEXT('L')> }, nullptr);
		Test.Loop.AddRegistered();
		Test.Loop.AddRegistered();
	}
	CHECK(Test.Loop.Init());
	CHECK(Test.Ran == TEXT("ASL"));

	TStringBuilder<512> Plan;
	Test.Loop.DumpPlan(Plan);
	const FStringView PlanView = Plan.ToView();
	CHECK(PlanView.Contains(TEXTVIEW("MainLoopStepsTest.Auto")));
	CHECK(PlanView.Contains(TEXTVIEW("after A")));
	CHECK(PlanView.Contains(TEXTVIEW("MainLoopStepsTest.cpp(")));

	FLoop Other(Test.Context);
	Other.AddRegistered();
	CHECK(Other.Init());
	CHECK(Test.Ran == TEXT("ASL"));
}

namespace
{

// A module that only this test loads, so a step can load it the way a loading phase loads a plugin module.
const ANSICHAR TestModule[] = "MainLoopStepsTestModule";
inline constexpr FStepId ModuleStepAtLoad("MainLoopStepsTest.ModuleStepAtLoad");

struct FTestModuleUnloaded
{
	// Registered by the first test, since the module manager reads the command line when it is created.
	FTestModuleUnloaded()
	{
		static FStaticallyLinkedModuleRegistrant<FDefaultModuleImpl> Registrant(TestModule);
	}

	~FTestModuleUnloaded()
	{
		FModuleManager::Get().UnloadModule(TestModule);
	}
};

// A library registers its steps while it loads. A module linked into the executable has registered them at startup.
void LoadTestModule(FContext& Context)
{
	Ran<TEXT('A')>(Context);
	Context.Add<FAutoStep>(ModuleStepAtLoad, FStep{ .Id = ModuleStepAtLoad, .Function = Ran<TEXT('N')>, .After = { A }, .Before = { B } }, TestModule);
	FModuleManager::Get().LoadModule(TestModule);
}

void LoadTestModuleOnly(FContext& Context)
{
	Ran<TEXT('B')>(Context);
	FModuleManager::Get().LoadModule(TestModule);
}

struct FLogCapture : FOutputDevice
{
	UE::FMutex Mutex;
	FString Text;

	FLogCapture()
	{
		GLog->AddOutputDevice(this);
	}

	~FLogCapture()
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* V, ELogVerbosity::Type, const FName&) override
	{
		UE::TUniqueLock Lock(Mutex);
		Text += V;
	}
};

} // namespace

TEST_CASE("MainLoop::Steps::ModuleSteps", "[MainLoop][Smoke]")
{
	FTestModuleUnloaded ModuleUnloaded;

	SECTION("Steps of a module join when a step loads it, whenever they were registered")
	{
		FTestLoop Test;
		FAutoStep AtStartup({ .Id = FStepId("MainLoopStepsTest.ModuleStepAtStartup"), .Function = Ran<TEXT('M')>, .After = { A }, .Before = { B } }, TestModule);
		const FStep Chain[] =
		{
			{ .Id = A, .Function = LoadTestModule },
			{ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { A } },
			{ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { B } },
			{ .Id = D, .Function = Ran<TEXT('D')>, .Requires = { C } },
		};
		Test.Loop.Add(Chain);
		Test.Loop.AddRegistered();
		// Requiring a phase requires the ones before it and none after.
		Test.Loop.Require({ C });

		TStringBuilder<512> Plan;
		Test.Loop.DumpPlan(Plan);
		CHECK(!Plan.ToView().Contains(TEXTVIEW("ModuleStepAtStartup")));

		CHECK(Test.Loop.Init());
		CHECK((Test.Ran == TEXT("AMNBC") || Test.Ran == TEXT("ANMBC")));
	}

	SECTION("A module step ordered before a step that ran does not resolve")
	{
		FTestLoop Test;
		FAutoStep TooLate({ .Id = FStepId("MainLoopStepsTest.TooLate"), .Function = Ran<TEXT('M')>, .Before = { A } }, TestModule);
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Test.Loop.Add({ .Id = B, .Function = LoadTestModuleOnly, .Requires = { A } });
		Test.Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { B } });
		Test.Loop.AddRegistered();

		FLogCapture Log;
		CHECK(!Test.Loop.Init());
		GLog->FlushThreadedLogs();
		CHECK(Test.Context.GetExitCode() == 1);
		CHECK(Test.Ran == TEXT("AB"));
#if !NO_LOGGING
		UE::TUniqueLock Lock(Log.Mutex);
		CHECK(Log.Text.Contains(TEXT("'MainLoopStepsTest.TooLate' must run before 'A', which has already run. It is registered by module 'MainLoopStepsTestModule', which step 'B' loaded")));
#endif
	}
}

namespace
{

inline constexpr FStepId Waits("MainLoopStepsTest.Waits");
inline constexpr FStepId WaitsToo("MainLoopStepsTest.WaitsToo");

} // namespace

TEST_CASE("MainLoop::Steps::AutoStepWaitsForWhatItRequires", "[MainLoop][Smoke]")
{
	SECTION("A registered step whose requirement is never added does not run, and the loop does not fail")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B } }, nullptr);
			FAutoStep ExitStep({ .Id = Waits, .Phase = EPhase::Exit, .Function = Ran<TEXT('w')> }, nullptr);
			// Waits for a step that waits.
			FAutoStep Chained({ .Id = WaitsToo, .Function = Ran<TEXT('V')>, .Requires = { Waits } }, nullptr);
			FAutoStep UpdateStep({ .Id = C, .Phase = EPhase::Update, .Function = Ran<TEXT('3')>, .Requires = { B } }, nullptr);
			Test.Loop.AddRegistered();
		}
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Test.Loop.Require({ A });
		CHECK(Test.Loop.Init());
		Test.Loop.Update();

		TStringBuilder<512> Plan;
		Test.Loop.DumpPlan(Plan);
		const FStringView PlanView = Plan.ToView();
		CHECK(PlanView.Contains(TEXTVIEW("Waiting\n")));
		CHECK(PlanView.Contains(TEXTVIEW("MainLoopStepsTest.Waits ")));
		CHECK(PlanView.Contains(TEXTVIEW("for B ")));
		CHECK(PlanView.Contains(TEXTVIEW("for MainLoopStepsTest.Waits ")));

		Test.Loop.Exit();
		CHECK(Test.Ran == TEXT("A"));
		CHECK(Test.Context.GetExitCode() == 0);
	}

	SECTION("A registered step joins once what it requires is added, in order after it")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B }, .Before = { C } }, nullptr);
			FAutoStep ExitStep({ .Id = Waits, .Phase = EPhase::Exit, .Function = Ran<TEXT('w')> }, nullptr);
			FAutoStep Chained({ .Id = WaitsToo, .Function = Ran<TEXT('V')>, .Requires = { Waits } }, nullptr);
			Test.Loop.AddRegistered();
		}
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Test.Loop.Require({ A });
		CHECK(Test.Loop.Init());
		CHECK(Test.Ran == TEXT("A"));

		// A second stage adds what it waits for.
		Test.Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { A } });
		Test.Loop.Add({ .Id = C, .Function = Ran<TEXT('C')>, .Requires = { B } });
		Test.Loop.Require({ C });
		CHECK(Test.Loop.Init());
		CHECK(Test.Ran == TEXT("ABWCV"));

		// Only this test's steps: a test host that links more modules has registered steps of theirs that wait.
		TStringBuilder<1024> Plan;
		Test.Loop.DumpPlan(Plan);
		const int32 WaitingAt = Plan.ToView().Find(TEXTVIEW("Waiting\n"));
		CHECK((WaitingAt == INDEX_NONE || !Plan.ToView().RightChop(WaitingAt).Contains(TEXTVIEW("MainLoopStepsTest."))));

		Test.Loop.Exit();
		CHECK(Test.Ran == TEXT("ABWCVw"));
	}

	SECTION("A registered step waits while what it requires is added but cannot resolve, as in a cook without an RHI")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B } }, nullptr);
			Test.Loop.AddRegistered();
		}
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Test.Loop.Add({ .Id = B, .Function = Ran<TEXT('B')>, .Requires = { Missing } });
		Test.Loop.Require({ A });
		CHECK(Test.Loop.Init());
		CHECK(Test.Ran == TEXT("A"));

		TStringBuilder<512> Plan;
		Test.Loop.DumpPlan(Plan);
		CHECK(Plan.ToView().Contains(TEXTVIEW("for B ")));
	}

	SECTION("A registered step does not pull what it requires ahead of a table that runs top to bottom")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B }, .Before = { C } }, nullptr);
			Test.Loop.AddRegistered();
		}
		const FStep Table[] =
		{
			{ .Id = A, .Function = Ran<TEXT('A')> },
			{ .Id = B, .Function = Ran<TEXT('B')> },
			{ .Id = C, .Function = Ran<TEXT('C')> },
			{ .Id = D, .Function = Ran<TEXT('D')> },
		};
		Test.Loop.Add(Table);
		Test.Loop.Require({ A, B, C, D });
		CHECK(Test.Loop.Init());
		CHECK(Test.Ran == TEXT("ABWCD"));
	}

	SECTION("Requiring a registered step that waits does not resolve, though its exit step is ready")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B } }, nullptr);
			FAutoStep ExitStep({ .Id = Waits, .Phase = EPhase::Exit, .Function = Ran<TEXT('w')> }, nullptr);
			Test.Loop.AddRegistered();
		}
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')> });
		Test.Loop.Require({ A, Waits });

		FLogCapture Log;
		CHECK(!Test.Loop.Init());
		GLog->FlushThreadedLogs();
		CHECK(Test.Context.GetExitCode() == 1);
		CHECK(Test.Ran.IsEmpty());
#if !NO_LOGGING
		UE::TUniqueLock Lock(Log.Mutex);
		CHECK(Log.Text.Contains(TEXT("Step 'MainLoopStepsTest.Waits' is required but not added, or waits for a step it requires")));
#endif
	}

	SECTION("What exit steps require does not make a registered step wait")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { D } }, nullptr);
			Test.Loop.AddRegistered();
		}
		// Init D requires C, and exit C requires D: each phase resolves on its own.
		Test.Loop.Add({ .Id = C, .Function = Ran<TEXT('C')> });
		Test.Loop.Add({ .Id = D, .Function = Ran<TEXT('D')>, .Requires = { C } });
		Test.Loop.Add({ .Id = C, .Phase = EPhase::Exit, .Function = Ran<TEXT('c')>, .Requires = { D } });
		Test.Loop.Require({ D });
		CHECK(Test.Loop.Init());
		CHECK(Test.Ran == TEXT("CDW"));
	}

	SECTION("A step that requires a registered step that waits does not resolve")
	{
		FTestLoop Test;
		{
			FAutoStep InitStep({ .Id = Waits, .Function = Ran<TEXT('W')>, .Requires = { B } }, nullptr);
			Test.Loop.AddRegistered();
		}
		Test.Loop.Add({ .Id = A, .Function = Ran<TEXT('A')>, .Requires = { Waits } });

		FLogCapture Log;
		CHECK(!Test.Loop.Init());
		GLog->FlushThreadedLogs();
		CHECK(Test.Context.GetExitCode() == 1);
		CHECK(Test.Ran.IsEmpty());
#if !NO_LOGGING
		UE::TUniqueLock Lock(Log.Mutex);
		CHECK(Log.Text.Contains(TEXT("Step 'A' requires 'MainLoopStepsTest.Waits', which is not added or waits for a step it requires")));
#endif
	}
}

} // namespace UE::MainLoop

#endif // WITH_LOW_LEVEL_TESTS
