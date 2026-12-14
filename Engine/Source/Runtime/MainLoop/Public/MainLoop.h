// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/StringFwd.h"
#include "CoreTypes.h"
#include "MainLoopContext.h"
#include "MainLoopStep.h"
#include "Templates/PimplPtr.h"

#define UE_API MAINLOOP_API

namespace UE::MainLoop
{

class FPlanner;

// For hosts: plans steps and runs them. A phase runs its steps in the order they were added, moved only as far as
// their rows say (FStep::Requires, After, Before); exit starts from the reverse of the init order instead.
//
// Init runs every planned init step once, the thread safe ones as tasks unless -MainLoopSerial is given. While
// tasks run, the calling thread goes on with the first step in that order whose requirements are done. Update and
// Exit then call the steps whose init steps have run, one after the other on the calling thread. A step whose
// FStep::Condition is false is skipped.
//
// Steps can be added and required at any time, also by a running step through FContext::GetLoop. Init picks up
// what an init step changes before it runs the next one; update and exit pick up a change at the next call. An
// init step that is ordered before one that has already run, or started as a task, does not resolve.
//
// Not thread safe: one thread changes and drives the loop. While a phase runs, Add, AddRegistered and Require from any
// other thread, so from a step that runs as a task, are refused with an ensure and change nothing. Such a step can
// still load a module: init takes the steps it registers when the task has finished.
class FLoop
{
public:
	UE_API explicit FLoop(FContext& InContext);
	// Runs Exit when Init has run since the last Exit.
	UE_API ~FLoop();

	FLoop(const FLoop&) = delete;
	FLoop& operator=(const FLoop&) = delete;

	UE_API void Add(const FStep& Step);
	UE_API void Add(TConstArrayView<FStep> InSteps);
	// Adds the registered steps of the loaded modules that this loop does not have yet. They take part without being
	// required. From then on init does the same after a step that loaded a module or registered a step. A registered
	// step waits, out of the plan and without an error, until every step it requires is added; DumpPlan lists it.
	UE_API void AddRegistered();

	// Limits the init steps to these ids and the ids they require. Without it every added init step takes part.
	// Update and exit steps with no init step of their own always take part.
	UE_API void Require(TConstArrayView<FStepId> Ids);

	// Runs the init steps that are planned and have not run, including the ones steps add on the way. To init in
	// stages, require more and call it again. Returns false when a step requested exit. Steps that do not resolve
	// request exit with code 1 and no further step starts, so a caller that gets false returns the exit code of the context.
	UE_API bool Init();

	// -MainLoopPlan logs the plan at the first update or exit after it changed.
	UE_API void Update();

	// Does nothing unless Init has been called since the last Exit. Ends by releasing the objects published to the context since Init was first called;
	// the ones published before it stay. The exit request stays until the next Init. The loop can be initialized
	// again after, unless it holds steps that run once per process (see GetProcessSteps).
	UE_API void Exit();

	// Every phase in plan order: name, whether it runs as a task, state, what the step waits for and where it was written. Init steps
	// are "ran" or not, update and exit steps "live" or not, a step whose condition was false is "skipped", and steps
	// planned after init started are marked "late". The state of update and exit steps is from the last update or exit.
	UE_API void DumpPlan(FStringBuilderBase& Out) const;

	UE_API FContext& GetContext() const;

private:
	TPimplPtr<FPlanner> Planner;
};

} // namespace UE::MainLoop

#undef UE_API
