// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MainLoopPlanner.h"

#include "Algo/AllOf.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CString.h"
#include "Misc/PathViews.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Tasks/Task.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include <cstdio>

DEFINE_LOG_CATEGORY_STATIC(LogMainLoop, Log, All);

namespace UE::MainLoop
{

// The steps may not resolve before the Logging step has run, so the error also goes where nothing has to be up.
static void ReportPlanError(const FString& Message)
{
	UE_LOGF(LogMainLoop, Error, "%ls", *Message);
	FPlatformMisc::LowLevelOutputDebugStringf(TEXT("LogMainLoop: Error: %s\n"), *Message);
	fprintf(stderr, "LogMainLoop: Error: %s\n", TCHAR_TO_UTF8(*Message));
}

#define UE_MAINLOOP_PLAN_ERROR(Format, ...) ReportPlanError(FString::Printf(TEXT(Format), ##__VA_ARGS__))

static const TCHAR* GetPhaseName(EPhase Phase)
{
	switch (Phase)
	{
	case EPhase::Init: return TEXT("Init");
	case EPhase::Update: return TEXT("Update");
	default: return TEXT("Exit");
	}
}

template <int32 MaxNum>
static bool Contains(const TStepIds<MaxNum>& Ids, FStepId Id)
{
	return MakeArrayView(Ids.Ids, Ids.Num).Contains(Id);
}

FPlanner::FPlanner(FLoop& InLoop, FContext& InContext)
	: Context(InContext)
	, Loop(InLoop)
{
}

FPlanner::~FPlanner()
{
	if (ModulesChanged.IsValid())
	{
		FModuleManager::Get().OnModulesChanged().Remove(ModulesChanged);
	}
	if (State == EState::Started || State == EState::Failed)
	{
		Exit();
	}
}

bool FPlanner::Changed()
{
	// A step that runs as a task would change the steps under the thread that reads them.
	if (!ensureAlwaysMsgf(State != EState::Running || RunThread == FPlatformTLS::GetCurrentThreadId(),
		TEXT("Only a step on the thread that drives the loop can change it")))
	{
		return false;
	}
	bDirty = true;
	return true;
}

void FPlanner::Add(TConstArrayView<FStep> InSteps)
{
	if (!Changed())
	{
		return;
	}
	for (const FStep& Step : InSteps)
	{
		checkf(Step.Id.Name, TEXT("A step needs an id"));
		Steps.Add(FEntry{ Step });
	}
}

void FPlanner::AddRegistered()
{
	if (!Changed())
	{
		return;
	}
	if (!ModulesChanged.IsValid())
	{
		ModulesChanged = FModuleManager::Get().OnModulesChanged().AddLambda([](FName, EModuleChangeReason) { FAutoStep::MarkChanged(); });
	}
	TakeRegistered(nullptr);
}

void FPlanner::TakeRegistered(const ANSICHAR* After)
{
	TakenVersion = FAutoStep::Visit(TakenVersion, [this, After](const FAutoStep& AutoStep)
	{
		if (!Registered.Contains(AutoStep.Serial) && (!AutoStep.Module || FModuleManager::Get().IsModuleLoaded(AutoStep.Module)))
		{
			Registered.Add(AutoStep.Serial);
			Add(MakeArrayView(&AutoStep.Step, 1));
			FEntry& Entry = Steps.Last();
			Entry.bRegistered = true;
			Entry.bWaiting = true;
			Entry.Module = AutoStep.Module;
			Entry.TakenAfter = After;
		}
	});
}

void FPlanner::Require(TConstArrayView<FStepId> Ids)
{
	if (Changed())
	{
		Required.Append(Ids);
	}
}

int32 FPlanner::Find(FStepId Id, EPhase Phase) const
{
	return Steps.IndexOfByPredicate([Id, Phase](const FStep& Step) { return Step.Id == Id && Step.Phase == Phase; });
}

bool FPlanner::IsLive(const FStep& Step, bool bPlanned) const
{
	auto IsUp = [this, bPlanned](FStepId Id)
	{
		const int32 InitStep = Find(Id, EPhase::Init);
		return InitStep == INDEX_NONE || (bPlanned ? Steps[InitStep].bPlanned : Steps[InitStep].State == EStepState::Done);
	};

	if (!IsUp(Step.Id))
	{
		return false;
	}
	for (const FStepId& Id : Step.Requires)
	{
		if (!IsUp(Id))
		{
			return false;
		}
	}
	return true;
}

TBitArray<> FPlanner::GetLive(EPhase Phase) const
{
	TBitArray<> Live(false, Steps.Num());
	for (const FPlanned& Planned : Plans[int32(Phase)])
	{
		const FEntry& Step = Steps[Planned.Step];
		bool bLive = IsLive(Step, false);
		// The update steps it requires are earlier in the plan.
		for (int32 Wait : Planned.Waits)
		{
			bLive &= Phase != EPhase::Update || Live[Wait] || !Contains(Step.Requires, Steps[Wait].Id);
		}
		Live[Planned.Step] = bLive;
	}
	return Live;
}

void FPlanner::Bake()
{
	bStale = false;
	for (EPhase Phase : { EPhase::Update, EPhase::Exit })
	{
		const TBitArray<> Live = GetLive(Phase);
		TArray<FBaked>& Out = Baked[int32(Phase)];
		Out.Reset();
		for (const FPlanned& Planned : Plans[int32(Phase)])
		{
			FEntry& Step = Steps[Planned.Step];
			Step.State = !Live[Planned.Step] ? EStepState::Idle
				: Step.Condition && !Step.Condition(Context) ? EStepState::Skipped : EStepState::Done;
			if (Step.State == EStepState::Done && Step.Function)
			{
				Out.Add({ Step.Function, Step.Id.Name });
			}
		}
	}
	if (State == EState::Failed)
	{
		Baked[int32(EPhase::Update)].Reset();
	}
}

bool FPlanner::Validate() const
{
	for (int32 Index = 0; Index < Steps.Num(); ++Index)
	{
		const FEntry& Step = Steps[Index];
		if (Contains(Step.Requires, Step.Id) || Contains(Step.After, Step.Id) || Contains(Step.Before, Step.Id))
		{
			UE_MAINLOOP_PLAN_ERROR("Step '%hs' in %ls requires or orders itself", Step.Id.Name, GetPhaseName(Step.Phase));
			return false;
		}
		for (int32 OtherIndex = 0; OtherIndex < Index; ++OtherIndex)
		{
			const FEntry& Other = Steps[OtherIndex];
			if (Step.Id == Other.Id && Step.Phase == Other.Phase)
			{
				UE_MAINLOOP_PLAN_ERROR("Step '%hs' is added twice to %ls", Step.Id.Name, GetPhaseName(Step.Phase));
				return false;
			}
		}
	}
	return true;
}

bool FPlanner::StandsFor(const FStep& Step) const
{
	return Step.Phase == EPhase::Init || Find(Step.Id, EPhase::Init) == INDEX_NONE;
}

bool FPlanner::IsAdded(FStepId Id) const
{
	return Steps.ContainsByPredicate([this, Id](const FEntry& Step) { return Step.Id == Id && !Step.bWaiting && StandsFor(Step); });
}

// An id is complete once it is added and what the steps that stand for it require is complete, all the way down. A
// registered step waits until what it requires is complete, so a step that is added but cannot resolve does not pull it
// in. Steps are never taken out, so a step that stops waiting does not wait again. Registered steps that require each
// other wait.
void FPlanner::MarkWaiting()
{
	auto IsComplete = [this](FStepId Id) { return Complete.Contains(Id); };
	Complete.Reset();
	// Most plans have no step that waits.
	if (!Steps.ContainsByPredicate([](const FEntry& Step) { return Step.bWaiting; }))
	{
		return;
	}
	for (bool bChanged = true; bChanged;)
	{
		bChanged = false;
		for (const FEntry& Step : Steps)
		{
			if (!Complete.Contains(Step.Id) && StandsFor(Step) && Algo::AllOf(Steps, [this, Id = Step.Id, &IsComplete](const FEntry& Other) { return !(Other.Id == Id) || !StandsFor(Other) || Algo::AllOf(Other.Requires, IsComplete); }))
			{
				Complete.Add(Step.Id);
				bChanged = true;
			}
		}
	}
	for (FEntry& Step : Steps)
	{
		Step.bWaiting = Step.bWaiting && !Algo::AllOf(Step.Requires, IsComplete);
	}
}

// Fills the plan with the candidates in an order that respects their dependencies and otherwise keeps the order they
// are given in. With bChain, a candidate that declares no order also waits for the previous such candidate.
bool FPlanner::Sort(TConstArrayView<int32> Candidates, bool bChain, FPlan& Plan) const
{
	const int32 Num = Candidates.Num();
	Plan.Reset(Num);
	// An exit step needs what it requires to still be up, so it runs before the exit steps of those ids.
	const bool bExit = Num && Steps[Candidates[0]].Phase == EPhase::Exit;

	// Indices into Candidates.
	TArray<TArray<int32, TInlineAllocator<4>>> Dependencies;
	Dependencies.SetNum(Num);
	int32 PreviousChained = INDEX_NONE;
	for (int32 Index = 0; Index < Num; ++Index)
	{
		const FStep& Step = Steps[Candidates[Index]];
		for (int32 OtherIndex = 0; OtherIndex < Num; ++OtherIndex)
		{
			const FStep& Other = Steps[Candidates[OtherIndex]];
			const bool bRequired = bExit ? Contains(Other.Requires, Step.Id) : Contains(Step.Requires, Other.Id);
			if (OtherIndex != Index && (bRequired || Contains(Step.After, Other.Id) || Contains(Other.Before, Step.Id)))
			{
				Dependencies[Index].Add(OtherIndex);
			}
		}
		if (bChain && !Step.Requires.Num && !Step.After.Num && !Step.Before.Num)
		{
			if (PreviousChained != INDEX_NONE)
			{
				Dependencies[Index].AddUnique(PreviousChained);
			}
			PreviousChained = Index;
		}
	}

	enum class EMark : uint8 { None, Visiting, Placed };
	TArray<EMark> Marks;
	Marks.SetNumZeroed(Num);

	auto Place = [&](auto& Self, int32 Index) -> bool
	{
		if (Marks[Index] == EMark::Placed)
		{
			return true;
		}
		const FStep& Step = Steps[Candidates[Index]];
		if (Marks[Index] == EMark::Visiting)
		{
			UE_MAINLOOP_PLAN_ERROR("Step '%hs' is part of a dependency cycle in %ls", Step.Id.Name, GetPhaseName(Step.Phase));
			return false;
		}
		Marks[Index] = EMark::Visiting;
		for (int32 Dependency : Dependencies[Index])
		{
			if (!Self(Self, Dependency))
			{
				return false;
			}
		}
		Marks[Index] = EMark::Placed;
		FPlanned& Planned = Plan.AddDefaulted_GetRef();
		Planned.Step = Candidates[Index];
		for (int32 Dependency : Dependencies[Index])
		{
			Planned.Waits.Add(Candidates[Dependency]);
		}
		return true;
	};

	for (int32 Index = 0; Index < Num; ++Index)
	{
		if (!Place(Place, Index))
		{
			return false;
		}
	}
	return true;
}

// Plans all three phases, so that a cycle in update or exit fails here and not at exit. The plans are replaced only
// when everything resolves: exit still runs the last good plan after a failure.
bool FPlanner::Resolve()
{
	if (!Validate())
	{
		return false;
	}
	MarkWaiting();

	TArray<FStepId, TInlineAllocator<32>> Ids;
	for (const FStepId& Id : Required)
	{
		if (!IsAdded(Id))
		{
			UE_MAINLOOP_PLAN_ERROR("Step '%hs' is required but not added, or waits for a step it requires (see DumpPlan)", Id.Name);
			return false;
		}
		Ids.AddUnique(Id);
	}
	for (const FEntry& Step : Steps)
	{
		if (Step.bRegistered && !Step.bWaiting)
		{
			Ids.AddUnique(Step.Id);
		}
	}
	for (int32 Index = 0; Index < Ids.Num(); ++Index)
	{
		const FStepId Id = Ids[Index];
		for (const FEntry& Step : Steps)
		{
			if (Step.Id == Id && !Step.bWaiting)
			{
				for (const FStepId& Other : Step.Requires)
				{
					Ids.AddUnique(Other);
				}
			}
		}
	}

	// The init plan so far keeps its order. Steps that are new to it follow in the order they were added, and move
	// ahead of the steps that are ordered after them.
	FPlan New[3];
	FPlan& Init = New[int32(EPhase::Init)];
	TArray<int32, TInlineAllocator<32>> Candidates;
	for (const FPlanned& Planned : Plans[int32(EPhase::Init)])
	{
		Candidates.Add(Planned.Step);
	}
	// Registered steps go last, and only their order moves them ahead: what they require must not pull a step of a table
	// that runs top to bottom ahead of the steps above it.
	for (bool bRegistered : { false, true })
	{
		for (int32 Index = 0; Index < Steps.Num(); ++Index)
		{
			const FEntry& Step = Steps[Index];
			if (Step.Phase == EPhase::Init && Step.bRegistered == bRegistered && !Step.bPlanned && !Step.bWaiting && (Required.IsEmpty() || Ids.Contains(Step.Id)))
			{
				Candidates.Add(Index);
			}
		}
	}
	if (!Sort(Candidates, false, Init))
	{
		return false;
	}
	const bool bStarted = State == EState::Running || State == EState::Started;
	for (const FPlanned& Planned : Init)
	{
		FEntry& Step = Steps[Planned.Step];
		for (int32 Wait : Planned.Waits)
		{
			if (Step.State != EStepState::Idle && Steps[Wait].State == EStepState::Idle)
			{
				const FEntry& Late = Steps[Wait];
				TStringBuilder<128> Origin;
				if (Late.Module && Late.TakenAfter)
				{
					Origin.Appendf(TEXT(". It is registered by module '%hs', which step '%hs' loaded"), Late.Module, Late.TakenAfter);
				}
				UE_MAINLOOP_PLAN_ERROR("Step '%hs' must run before '%hs', which has already run%ls", Late.Id.Name, Step.Id.Name, *Origin);
				return false;
			}
		}
		Step.bLate = Step.bPlanned ? Step.bLate : bStarted;
		Step.bPlanned = true;
	}

	Candidates.Reset();
	for (int32 Index = 0; Index < Steps.Num(); ++Index)
	{
		if (Steps[Index].Phase == EPhase::Update && !Steps[Index].bWaiting && IsLive(Steps[Index], true))
		{
			Candidates.Add(Index);
		}
	}
	// An update step also drops out when an update step it requires did.
	for (int32 Index = 0; Index < Candidates.Num(); ++Index)
	{
		for (const FStepId& Id : Steps[Candidates[Index]].Requires)
		{
			const int32 Other = Find(Id, EPhase::Update);
			if (Other != INDEX_NONE && !Candidates.Contains(Other))
			{
				Candidates.RemoveAt(Index);
				Index = -1;
				break;
			}
		}
	}
	if (!Sort(Candidates, false, New[int32(EPhase::Update)]))
	{
		return false;
	}

	// Exit steps without an init step first, then the rest in reverse init order.
	Candidates.Reset();
	for (int32 Index = 0; Index < Steps.Num(); ++Index)
	{
		if (Steps[Index].Phase == EPhase::Exit && !Steps[Index].bWaiting && Find(Steps[Index].Id, EPhase::Init) == INDEX_NONE && IsLive(Steps[Index], true))
		{
			Candidates.Add(Index);
		}
	}
	for (int32 Position = Init.Num() - 1; Position >= 0; --Position)
	{
		const int32 ExitStep = Find(Steps[Init[Position].Step].Id, EPhase::Exit);
		if (ExitStep != INDEX_NONE && !Steps[ExitStep].bWaiting && IsLive(Steps[ExitStep], true))
		{
			Candidates.Add(ExitStep);
		}
	}
	if (!Sort(Candidates, true, New[int32(EPhase::Exit)]))
	{
		return false;
	}

	// Only the steps that take part need what they require.
	for (const FPlan& Plan : New)
	{
		for (const FPlanned& Planned : Plan)
		{
			for (const FStepId& Id : Steps[Planned.Step].Requires)
			{
				if (!IsAdded(Id))
				{
					UE_MAINLOOP_PLAN_ERROR("Step '%hs' requires '%hs', which is not added or waits for a step it requires", Steps[Planned.Step].Id.Name, Id.Name);
					return false;
				}
			}
		}
	}

	for (int32 Phase = 0; Phase < UE_ARRAY_COUNT(Plans); ++Phase)
	{
		Plans[Phase] = MoveTemp(New[Phase]);
	}
	// Without worker threads a task runs inside Launch, on this thread and in the middle of planning what to start.
	bSerial = Context.HasParam(TEXT("MainLoopSerial")) || !FPlatformProcess::SupportsMultithreading();
	bPlanLogged = false;
	return true;
}

bool FPlanner::IsReady()
{
	if (bDirty && State != EState::Failed)
	{
		bDirty = false;
		if (!Resolve())
		{
			State = EState::Failed;
			Context.RequestExit(TEXT("MainLoop steps do not resolve"), 1);
		}
		bStale = true;
	}
	return State != EState::Failed;
}

void FPlanner::LogPlan()
{
	bPlanLogged = true;

	const bool bDisplayPlan = Context.HasParam(TEXT("MainLoopPlan"));
	if (bDisplayPlan || UE_LOG_ACTIVE(LogMainLoop, Verbose))
	{
		TStringBuilder<4096> Plan;
		DumpPlan(Plan);
		if (bDisplayPlan)
		{
			UE_LOGF(LogMainLoop, Display, "%ls", *Plan);
		}
		else
		{
			UE_LOGF(LogMainLoop, Verbose, "%ls", *Plan);
		}
	}
}

void FPlanner::DumpPlan(FStringBuilderBase& Out) const
{
	for (int32 Phase = 0; Phase < UE_ARRAY_COUNT(Plans); ++Phase)
	{
		const FPlan& Plan = Plans[Phase];
		const bool bInit = Phase == int32(EPhase::Init);
		Out << GetPhaseName(EPhase(Phase)) << TEXT('\n');
		for (int32 Position = 0; Position < Plan.Num(); ++Position)
		{
			const FEntry& Step = Steps[Plan[Position].Step];
			const bool bOn = Step.State == EStepState::Done;
			Out.Appendf(TEXT("  %2d %-20hs %-6s %-7s after "), Position, Step.Id.Name,
				!Step.Function ? TEXT("group") : bInit && Step.bThreadSafe ? TEXT("task") : TEXT("loop"),
				Step.State == EStepState::Skipped ? TEXT("skipped") : bInit ? (bOn ? TEXT("ran") : TEXT("-")) : (bOn ? TEXT("live") : TEXT("off")));
			if (Plan[Position].Waits.IsEmpty())
			{
				Out << TEXT('-');
			}
			for (int32 Wait : Plan[Position].Waits)
			{
				Out << (Wait == Plan[Position].Waits[0] ? TEXT("") : TEXT(",")) << Steps[Wait].Id.Name;
			}

			Out << TEXT("  ") << FPathViews::GetCleanFilename(WriteToString<260>(Step.File)) << TEXT('(') << Step.Line << TEXT(')')
				<< (Step.bLate ? TEXT("  late") : TEXT("")) << TEXT('\n');
		}
	}
	// As of the last plan.
	bool bAnyWaiting = false;
	for (const FEntry& Step : Steps)
	{
		if (Step.bWaiting)
		{
			Out << (bAnyWaiting ? TEXT("") : TEXT("Waiting\n"));
			Out.Appendf(TEXT("     %-20hs %-6s for "), Step.Id.Name, GetPhaseName(Step.Phase));
			bool bFirst = true;
			for (const FStepId& Id : Step.Requires)
			{
				if (!Complete.Contains(Id))
				{
					Out << (bFirst ? TEXT("") : TEXT(",")) << Id.Name;
					bFirst = false;
				}
			}
			Out << TEXT("  ") << FPathViews::GetCleanFilename(WriteToString<260>(Step.File)) << TEXT('(') << Step.Line << TEXT(")\n");
			bAnyWaiting = true;
		}
	}
}

// Running. Everything above plans.

// FTask::Wait and UE::Tasks::Wait block a named thread without running its tasks unless the awaited task is itself a
// task of that thread. FGraphEvent::Wait always runs them, so a step can send work to the game thread and wait for it.
static void WaitAndRunNamedThreadTasks(const UE::Tasks::FTask& Task)
{
	FGraphEventRef Done = FGraphEvent::CreateGraphEvent();
	UE::Tasks::Launch(TEXT("MainLoopStepsDone"), [Done] { Done->DispatchSubsequents(); }, UE::Tasks::Prerequisites(Task),
		UE::Tasks::ETaskPriority::Normal, UE::Tasks::EExtendedTaskPriority::Inline);
	Done->Wait();
}

bool FPlanner::Init()
{
	checkf(State != EState::Running, TEXT("A step cannot run its own loop"));
	if (State == EState::Exited)
	{
		// The request that ended the last run stayed readable after Exit. A failed loop keeps its request.
		Context.ResetExitRequest();
	}
	if (State == EState::Idle || State == EState::Exited)
	{
		ContextMark = Context.NumObjects.load(std::memory_order_relaxed);
	}
	if (IsReady())
	{
		RunInit();
	}
	return !Context.IsExitRequested();
}

void FPlanner::Update()
{
	if (bDirty)
	{
		IsReady();
	}
	RunBaked(EPhase::Update);
}

void FPlanner::Exit()
{
	// A failed loop stays failed, so the state does not tell that it has exited.
	if (ContextMark == INDEX_NONE)
	{
		return;
	}
	// Exit still undoes what ran when a later change to the plan failed.
	IsReady();
	RunBaked(EPhase::Exit);
	for (FEntry& Entry : Steps)
	{
		Entry.State = EStepState::Idle;
		Entry.bPlanned = false;
		Entry.bLate = false;
	}
	for (int32 Phase = 0; Phase < UE_ARRAY_COUNT(Plans); ++Phase)
	{
		Plans[Phase].Reset();
		Baked[Phase].Reset();
	}
	bDirty = true;
	if (State != EState::Failed)
	{
		State = EState::Exited;
	}
	Context.Release(ContextMark);
	ContextMark = INDEX_NONE;
}

void FPlanner::RunBaked(EPhase Phase)
{
	checkf(State != EState::Running, TEXT("A step cannot run its own loop"));
	if (bStale)
	{
		Bake();
	}
	if (!bPlanLogged)
	{
		LogPlan();
	}
	TGuardValue StateGuard(State, EState::Running);
	TGuardValue LoopGuard(Context.Loop, &Loop);
	RunThread = FPlatformTLS::GetCurrentThreadId();
	// What a step adds is planned and baked by the next call.
	for (const FBaked& Step : Baked[int32(Phase)])
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(Step.Name);
		Step.Function(Context);
	}
}

FPlanner::EStepState FPlanner::RunStep(const FStep& Step, FContext& Context)
{
	if (Step.Condition && !Step.Condition(Context))
	{
		return EStepState::Skipped;
	}
	if (Step.Function)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(Step.Id.Name);
		Step.Function(Context);
	}
	return EStepState::Done;
}

// Runs the planned init steps in rounds. A round starts every step that can be a task and whose waits have at least
// started, then runs the first step in plan order whose waits are done. When there is none, this thread waits for a
// task. So what overlaps follows from the dependencies, and the plan order only decides between steps that are ready.
void FPlanner::RunInit()
{
	TGuardValue LoopGuard(Context.Loop, &Loop);
	RunThread = FPlatformTLS::GetCurrentThreadId();
	State = EState::Running;

	using FStepTask = UE::Tasks::TTask<EStepState>;
	// By step index, for the steps that were started as tasks.
	TArray<FStepTask, TInlineAllocator<64>> Tasks;

	auto IsIdle = [this](int32 Step) { return Steps[Step].State == EStepState::Idle; };
	auto IsRunning = [this](int32 Step) { return Steps[Step].State == EStepState::Running; };
	auto IsPending = [this](int32 Step) { return Steps[Step].State < EStepState::Done; };

	// A step that ran, here or as a task, may have loaded a module with registered steps or added steps, which moves
	// the entries and, once planned again, the plan.
	auto Finish = [this](int32 Step, EStepState Result)
	{
		Steps[Step].State = Result;
		if (ModulesChanged.IsValid())
		{
			TakeRegistered(Steps[Step].Id.Name);
		}
		IsReady();
	};

	for (;;)
	{
		TArray<FStepTask, TInlineAllocator<8>> Running;
		for (int32 Index = 0; Index < Tasks.Num(); ++Index)
		{
			if (IsRunning(Index) && Tasks[Index].IsCompleted())
			{
				Finish(Index, Tasks[Index].GetResult());
			}
			if (IsRunning(Index))
			{
				Running.Add(Tasks[Index]);
			}
		}
		Tasks.SetNum(Steps.Num());

		// Once exit is requested no further step starts: a step that requests exit from a task can do so while this
		// thread is already inside a step. The plan is read every round, after the steps that finished changed it.
		const TConstArrayView<FPlanned> Plan = Context.IsExitRequested() ? TConstArrayView<FPlanned>() : Plans[int32(EPhase::Init)];

		// Before the task graph is up there is nothing to run a task on.
		const bool bTasks = !bSerial && FTaskGraphInterface::IsRunning();
		for (const FPlanned& Planned : Plan)
		{
			FEntry& Entry = Steps[Planned.Step];
			// A group is a task while it waits for tasks, so a step ordered after the group can start behind its members.
			const bool bTask = bTasks && (Entry.bThreadSafe || (!Entry.Function && Planned.Waits.ContainsByPredicate(IsRunning)));
			if (bTask && IsIdle(Planned.Step) && !Planned.Waits.ContainsByPredicate(IsIdle))
			{
				TArray<FStepTask, TInlineAllocator<4>> Waits;
				for (int32 Wait : Planned.Waits)
				{
					if (IsRunning(Wait))
					{
						Waits.Add(Tasks[Wait]);
					}
				}
				// A task that gets its turn after exit was requested does not run its step.
				Tasks[Planned.Step] = UE::Tasks::Launch(TEXT("MainLoopStep"), [Step = FStep(Entry), &StepContext = Context]
					{
						return StepContext.IsExitRequested() ? EStepState::Idle : RunStep(Step, StepContext);
					}, Waits);
				Entry.State = EStepState::Running;
				Running.Add(Tasks[Planned.Step]);
			}
		}

		const FPlanned* Ready = Plan.FindByPredicate([&](const FPlanned& Planned)
			{
				return IsIdle(Planned.Step) && !Planned.Waits.ContainsByPredicate(IsPending);
			});
		if (Ready)
		{
			const int32 Index = Ready->Step;
			Finish(Index, RunStep(FStep(Steps[Index]), Context));
		}
		else if (Running.IsEmpty())
		{
			break;
		}
		else
		{
			WaitAndRunNamedThreadTasks(UE::Tasks::Any(Running));
		}
	}

	if (State == EState::Running)
	{
		State = EState::Started;
	}
	bStale = true;
}

} // namespace UE::MainLoop
