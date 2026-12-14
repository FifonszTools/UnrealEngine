// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/StringFwd.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "MainLoopContext.h"
#include "MainLoopStep.h"

namespace UE::MainLoop
{

class FLoop;

// What is behind FLoop: the steps, their plan per phase and the run of a phase.
class FPlanner
{
public:
	FPlanner(FLoop& InLoop, FContext& InContext);
	~FPlanner();

	void Add(TConstArrayView<FStep> InSteps);
	void AddRegistered();
	void Require(TConstArrayView<FStepId> Ids);
	bool Init();
	void Update();
	void Exit();
	void DumpPlan(FStringBuilderBase& Out) const;

	FContext& Context;

private:
	enum class EState : uint8
	{
		Idle,
		// Inside a phase.
		Running,
		// Init has run and exit has not.
		Started,
		Exited,
		// The steps did not resolve, which is logged once. Only exit still does something, with the last plan that did resolve.
		Failed,
	};

	enum class EStepState : uint8
	{
		Idle,
		// As a task.
		Running,
		Done,
		// Its condition was false. Counts as done for what waits for it.
		Skipped,
	};

	struct FEntry : FStep
	{
		// Init steps: how far it got, until Exit. Update and exit steps: Done while baked.
		EStepState State = EStepState::Idle;
		// Init steps: in the plan, and whether it got there after init started.
		bool bPlanned = false;
		bool bLate = false;
		bool bRegistered = false;
		// Registered steps: a step it requires, or one that step requires, is not added yet. It stays out of every plan
		// until it is, and then does not wait again.
		bool bWaiting = false;
		// Registered steps: the module, and the step that had just run when the loop took it.
		const ANSICHAR* Module = nullptr;
		const ANSICHAR* TakenAfter = nullptr;
	};

	struct FPlanned
	{
		int32 Step = INDEX_NONE;
		// Step indices.
		TArray<int32, TInlineAllocator<4>> Waits;
	};

	using FPlan = TArray<FPlanned>;

	struct FBaked
	{
		void (*Function)(FContext&) = nullptr;
		const ANSICHAR* Name = nullptr;
	};

	// False, with an ensure, on any thread but the one that runs a phase.
	bool Changed();
	void TakeRegistered(const ANSICHAR* After);
	bool Validate() const;
	// What another step's Requires means by the step's id, as IsLive reads it: its init step when it has one, otherwise
	// its update or exit steps. The exit step of an init step that waits does not stand for the id.
	bool StandsFor(const FStep& Step) const;
	// A step that stands for this id is added and does not wait.
	bool IsAdded(FStepId Id) const;
	// Fills Complete and marks the registered steps that wait for a step they require.
	void MarkWaiting();
	bool Resolve();
	// Plans again when steps were added or required. A loop that fails to resolve requests exit.
	bool IsReady();
	// With bPlanned, as if every planned init step had run.
	bool IsLive(const FStep& Step, bool bPlanned) const;
	// By step index: the planned update or exit steps whose init steps have run.
	TBitArray<> GetLive(EPhase Phase) const;
	void Bake();
	void LogPlan();
	int32 Find(FStepId Id, EPhase Phase) const;
	bool Sort(TConstArrayView<int32> Candidates, bool bChain, FPlan& Plan) const;
	void RunInit();
	void RunBaked(EPhase Phase);
	// An init step, on the loop thread or in a task.
	static EStepState RunStep(const FStep& Step, FContext& Context);

	FLoop& Loop;
	TArray<FEntry> Steps;
	TArray<FStepId> Required;
	// As of the last plan: the ids whose steps that stand for them, and what those require, are all added.
	TArray<FStepId> Complete;
	// By phase.
	FPlan Plans[3];
	// By phase, init unused: the functions of the live steps in plan order, which is all update and exit run.
	TArray<FBaked> Baked[3];
	// Serials of the registered steps taken.
	TArray<uint32> Registered;
	// Valid once the loop takes registered steps.
	FDelegateHandle ModulesChanged;
	uint32 TakenVersion = 0;
	uint32 RunThread = 0;
	// The number of objects in the context when init started. Exit releases the ones published after, once per init.
	int32 ContextMark = INDEX_NONE;
	EState State = EState::Idle;
	bool bDirty = true;
	// The plan or what has run changed since the bake. Update and exit bake first, so no condition is asked during init.
	bool bStale = true;
	bool bSerial = false;
	bool bPlanLogged = false;
};

} // namespace UE::MainLoop
