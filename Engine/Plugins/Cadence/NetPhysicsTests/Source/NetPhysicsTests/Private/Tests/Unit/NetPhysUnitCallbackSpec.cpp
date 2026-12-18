// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitCallback
{
	struct FProbeCall
	{
		int32 ProbeId = INDEX_NONE;
		int32 Step = INDEX_NONE;
	};

	/** One pair of answers the two probes give to a rewind question, and what the rewind callback made of them. */
	struct FRewindQuery
	{
		int32 FirstAnswer = INDEX_NONE;
		int32 SecondAnswer = INDEX_NONE;
		int32 Result = MIN_int32;
	};

	/** What the probes of one case record, shared between the case and the physics thread. */
	class FProbeLog
	{
	public:
		void AddProbe(const Chaos::ISimCallbackObject* Probe)
		{
			FScopeLock ScopeLock(&Lock);
			Probes.Add(Probe);
		}

		void RecordInternal(int32 ProbeId, int32 Step)
		{
			FScopeLock ScopeLock(&Lock);
			InternalCalls.Add({ ProbeId, Step });
		}

		void RecordExternal(int32 ProbeId, int32 Step)
		{
			FScopeLock ScopeLock(&Lock);
			ExternalCalls.Add({ ProbeId, Step });
		}

		void ClearCalls()
		{
			FScopeLock ScopeLock(&Lock);
			InternalCalls.Reset();
			ExternalCalls.Reset();
		}

		int32 NumInternalCalls(int32 ProbeId) const
		{
			FScopeLock ScopeLock(&Lock);
			return NumCalls(InternalCalls, ProbeId);
		}

		int32 NumExternalCalls(int32 ProbeId) const
		{
			FScopeLock ScopeLock(&Lock);
			return NumCalls(ExternalCalls, ProbeId);
		}

		int32 MaxInternalCallsInOneStep(int32 ProbeId) const
		{
			FScopeLock ScopeLock(&Lock);
			return MaxCallsInOneStep(InternalCalls, ProbeId);
		}

		int32 MaxExternalCallsInOneStep(int32 ProbeId) const
		{
			FScopeLock ScopeLock(&Lock);
			return MaxCallsInOneStep(ExternalCalls, ProbeId);
		}

		/** Steps whose internal calls did not reach exactly the probes of ExpectedOrder in that order; OutNumSteps counts the steps seen. */
		int32 NumStepsOutOfOrder(TConstArrayView<int32> ExpectedOrder, int32& OutNumSteps) const
		{
			FScopeLock ScopeLock(&Lock);
			OutNumSteps = 0;
			int32 NumOutOfOrder = 0;
			int32 CallIndex = 0;
			while (CallIndex < InternalCalls.Num())
			{
				const int32 Step = InternalCalls[CallIndex].Step;
				TArray<int32> OrderInStep;
				while (CallIndex < InternalCalls.Num() && InternalCalls[CallIndex].Step == Step)
				{
					OrderInStep.Add(InternalCalls[CallIndex].ProbeId);
					++CallIndex;
				}
				++OutNumSteps;
				NumOutOfOrder += IsSameOrder(OrderInStep, ExpectedOrder) ? 0 : 1;
			}
			return NumOutOfOrder;
		}

		/** Physics thread: keeps the ids of this log's probes in the order the rewind callback holds them. */
		void SnapshotRegistered(const TArray<Chaos::ISimCallbackObject*>& RewindableCallbackObjects)
		{
			FScopeLock ScopeLock(&Lock);
			RegisteredIds.Reset();
			for (int32 Index = 0; Index < RewindableCallbackObjects.Num(); ++Index)
			{
				const int32 ProbeId = Probes.IndexOfByKey(RewindableCallbackObjects[Index]);
				if (ProbeId != INDEX_NONE)
				{
					RegisteredIds.Add(ProbeId);
				}
			}
			++NumSnapshots;
		}

		TArray<int32> GetRegisteredIds() const
		{
			FScopeLock ScopeLock(&Lock);
			return RegisteredIds;
		}

		int32 GetNumSnapshots() const
		{
			FScopeLock ScopeLock(&Lock);
			return NumSnapshots;
		}

		/** Physics thread: asks the rewind callback once per query while the probes give that query's answers. */
		void RunRewindQueries(Chaos::IRewindCallback& RewindCallback, int32 LastStep, TConstArrayView<FRewindQuery> Queries)
		{
			TArray<FRewindQuery> Answered(Queries);
			for (int32 QueryIndex = 0; QueryIndex < Answered.Num(); ++QueryIndex)
			{
				ArmedAnswers[0] = Answered[QueryIndex].FirstAnswer;
				ArmedAnswers[1] = Answered[QueryIndex].SecondAnswer;
				bArmed = true;
				Answered[QueryIndex].Result = RewindCallback.TriggerRewindIfNeeded_Internal(LastStep);
				bArmed = false;
			}
			FScopeLock ScopeLock(&Lock);
			RewindQueries = MoveTemp(Answered);
			RewindLastStep = LastStep;
		}

		/** Physics thread: INDEX_NONE unless a query is being asked, so the solver's own question never starts a rewind. */
		int32 GetArmedAnswer(int32 ProbeId) const
		{
			return (bArmed && ProbeId >= 0 && ProbeId < 2) ? ArmedAnswers[ProbeId] : INDEX_NONE;
		}

		int32 GetNumRewindQueries() const
		{
			FScopeLock ScopeLock(&Lock);
			return RewindQueries.Num();
		}

		int32 GetRewindResult(int32 QueryIndex) const
		{
			FScopeLock ScopeLock(&Lock);
			return RewindQueries.IsValidIndex(QueryIndex) ? RewindQueries[QueryIndex].Result : MIN_int32;
		}

		int32 GetRewindLastStep() const
		{
			FScopeLock ScopeLock(&Lock);
			return RewindLastStep;
		}

	private:
		static bool IsSameOrder(const TArray<int32>& Order, TConstArrayView<int32> ExpectedOrder)
		{
			bool bSame = Order.Num() == ExpectedOrder.Num();
			for (int32 Index = 0; bSame && Index < Order.Num(); ++Index)
			{
				bSame = Order[Index] == ExpectedOrder[Index];
			}
			return bSame;
		}

		static int32 NumCalls(const TArray<FProbeCall>& Calls, int32 ProbeId)
		{
			int32 Num = 0;
			for (int32 Index = 0; Index < Calls.Num(); ++Index)
			{
				Num += (Calls[Index].ProbeId == ProbeId) ? 1 : 0;
			}
			return Num;
		}

		static int32 MaxCallsInOneStep(const TArray<FProbeCall>& Calls, int32 ProbeId)
		{
			int32 MaxInStep = 0;
			for (int32 Index = 0; Index < Calls.Num(); ++Index)
			{
				if (Calls[Index].ProbeId != ProbeId)
				{
					continue;
				}
				int32 NumInStep = 0;
				for (int32 Other = 0; Other < Calls.Num(); ++Other)
				{
					NumInStep += (Calls[Other].ProbeId == ProbeId && Calls[Other].Step == Calls[Index].Step) ? 1 : 0;
				}
				MaxInStep = FMath::Max(MaxInStep, NumInStep);
			}
			return MaxInStep;
		}

		mutable FCriticalSection Lock;
		/** Indexed by probe id; only compared, never dereferenced. */
		TArray<const Chaos::ISimCallbackObject*> Probes;
		TArray<FProbeCall> InternalCalls;
		TArray<FProbeCall> ExternalCalls;
		TArray<int32> RegisteredIds;
		int32 NumSnapshots = 0;
		TArray<FRewindQuery> RewindQueries;
		int32 RewindLastStep = INDEX_NONE;
		/** Physics thread only. */
		int32 ArmedAnswers[2] = { INDEX_NONE, INDEX_NONE };
		bool bArmed = false;
	};

	using FProbeLogRef = TSharedRef<FProbeLog, ESPMode::ThreadSafe>;

	/** A sim callback with the options under test that reports the calls it gets to the log. */
	template <Chaos::ESimCallbackOptions TOptions>
	class TProbe : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, TOptions>
	{
	public:
		TProbe(const FProbeLogRef& InLog, int32 InProbeId, int16 InExecutionOrder)
			: Log(InLog)
			, ProbeId(InProbeId)
		{
			this->ExecutionOrder = InExecutionOrder;
			Log->AddProbe(this);
		}

		/** The forwarding of ProcessInputs_External only sees callbacks that produced an input for the step. */
		void ProduceInput_External()
		{
			this->GetProducerInputData_External();
		}

		virtual int32 TriggerRewindIfNeeded_Internal(int32 LastCompletedStep) override
		{
			return Log->GetArmedAnswer(ProbeId);
		}

		virtual FName GetFNameForStatId() const override
		{
			return FName(TEXT("NetPhysUnitCallbackProbe"));
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
		}

		virtual void OnProcessInputs_Internal(int32 PhysicsStep) override
		{
			Log->RecordInternal(ProbeId, PhysicsStep);
		}

		virtual void OnProcessInputs_External(int32 PhysicsStep) override
		{
			Log->RecordExternal(ProbeId, PhysicsStep);
		}

		FProbeLogRef Log;
		int32 ProbeId = INDEX_NONE;
	};

	using FRewindProbe = TProbe<Chaos::ESimCallbackOptions::Rewind>;
	using FPlainProbe = TProbe<Chaos::ESimCallbackOptions::Presimulate>;
	using FRewindNativeInternalProbe = TProbe<Chaos::ESimCallbackOptions::Rewind | Chaos::ESimCallbackOptions::ProcessInputsInternal>;
	using FRewindNativeExternalProbe = TProbe<Chaos::ESimCallbackOptions::Rewind | Chaos::ESimCallbackOptions::ProcessInputsExternal>;

	static FString JoinIds(TConstArrayView<int32> Ids)
	{
		return FString::JoinBy(Ids, TEXT(","), [](int32 Id) { return FString::FromInt(Id); });
	}
}

/** Unit.Callback: what the rewind callback of a networked physics world does with the rewindable sim callbacks of its solver. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitCallbackSpec, "Unit.Callback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up without a host and returns the solver of the server's world or of the owner's; null after a failed set-up. */
	Chaos::FPhysicsSolver* SetUpSolver(bool bOwnerWorld);
	/** Has the physics thread copy the registered probes of Log on its next step, and ticks that step. */
	void SnapshotRegistered(Chaos::FPhysicsSolver* Solver, const UE::NetPhysics::Tests::Private::UnitCallback::FProbeLogRef& Log);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitCallbackSpec)

void FNetPhysUnitCallbackSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitCallback;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-CBK-01 Rewindable sim callbacks register in execution order"), [this]()
	{
		Chaos::FPhysicsSolver* Solver = SetUpSolver(/*bOwnerWorld*/ false);
		if (Solver == nullptr || !Check(TEXT("U-CBK-01.1"), Solver->GetRewindCallback() != nullptr, TEXT("the server solver has no rewind callback")))
		{
			return;
		}

		/** Created out of execution order, so a list in creation order fails. */
		const FProbeLogRef Log = MakeShared<FProbeLog, ESPMode::ThreadSafe>();
		const int32 LateId = 0;
		const int32 EarlyId = 1;
		const int32 MiddleId = 2;
		const int32 PlainId = 3;
		FRewindProbe* Late = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, LateId, static_cast<int16>(30));
		FRewindProbe* Early = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, EarlyId, static_cast<int16>(-5));
		FRewindProbe* Middle = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, MiddleId, static_cast<int16>(10));
		FPlainProbe* Plain = Solver->CreateAndRegisterSimCallbackObject_External<FPlainProbe>(Log, PlainId, static_cast<int16>(0));
		Fixture.TickFrames(2);

		SnapshotRegistered(Solver, Log);
		const TArray<int32> Registered = Log->GetRegisteredIds();
		const TArray<int32> ExpectedOrder = { EarlyId, MiddleId, LateId };
		Check(TEXT("U-CBK-01.2"), Log->GetNumSnapshots() == 1 && !Registered.Contains(PlainId) && Registered.Num() == 3,
			FString::Printf(TEXT("the rewind callback holds the probes [%s], expected the three with the Rewind option and not probe %d without it"), *JoinIds(Registered), PlainId));
		Check(TEXT("U-CBK-01.3"), Registered == ExpectedOrder,
			FString::Printf(TEXT("the rewind callback holds the probes in the order [%s], expected ascending execution order [%s]"), *JoinIds(Registered), *JoinIds(ExpectedOrder)));

		Log->ClearCalls();
		const int32 NumFrames = 10;
		const int32 FrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld());
		Fixture.TickFrames(NumFrames);
		const int32 NumSolverSteps = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld()) - FrameBefore;
		int32 NumStepsSeen = 0;
		const int32 NumStepsOutOfOrder = Log->NumStepsOutOfOrder(ExpectedOrder, NumStepsSeen);
		LogValue(TEXT("SolverSteps"), NumSolverSteps);
		LogValue(TEXT("StepsSeen"), NumStepsSeen);
		Check(TEXT("U-CBK-01.4"), NumStepsSeen == NumSolverSteps && NumStepsOutOfOrder == 0,
			FString::Printf(TEXT("ProcessInputs_Internal reached the probes in another order than [%s] in %d of %d steps seen, with %d solver steps run"), *JoinIds(ExpectedOrder), NumStepsOutOfOrder, NumStepsSeen, NumSolverSteps));
		Check(TEXT("U-CBK-01.5"), Log->NumInternalCalls(PlainId) == 0,
			FString::Printf(TEXT("the probe without the Rewind option got %d ProcessInputs_Internal calls, expected none"), Log->NumInternalCalls(PlainId)));

		Solver->UnregisterAndFreeSimCallbackObject_External(Middle);
		Fixture.TickFrames(2);
		SnapshotRegistered(Solver, Log);
		const TArray<int32> RegisteredAfter = Log->GetRegisteredIds();
		const TArray<int32> ExpectedAfter = { EarlyId, LateId };
		Check(TEXT("U-CBK-01.6"), Log->GetNumSnapshots() == 2 && RegisteredAfter == ExpectedAfter,
			FString::Printf(TEXT("after unregistering probe %d the rewind callback holds [%s], expected [%s]"), MiddleId, *JoinIds(RegisteredAfter), *JoinIds(ExpectedAfter)));

		Solver->UnregisterAndFreeSimCallbackObject_External(Late);
		Solver->UnregisterAndFreeSimCallbackObject_External(Early);
		Solver->UnregisterAndFreeSimCallbackObject_External(Plain);
		Fixture.TickFrames(2);
	});

	Case(TEXT("U-CBK-02 ProcessInputs forwarding skips callbacks with the native option"), [this]()
	{
		Chaos::FPhysicsSolver* Solver = SetUpSolver(/*bOwnerWorld*/ false);
		if (Solver == nullptr || !Check(TEXT("U-CBK-02.1"), Solver->GetRewindCallback() != nullptr, TEXT("the server solver has no rewind callback")))
		{
			return;
		}

		const FProbeLogRef Log = MakeShared<FProbeLog, ESPMode::ThreadSafe>();
		const int32 ForwardedId = 0;
		const int32 NativeInternalId = 1;
		const int32 NativeExternalId = 2;
		FRewindProbe* Forwarded = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, ForwardedId, static_cast<int16>(0));
		FRewindNativeInternalProbe* NativeInternal = Solver->CreateAndRegisterSimCallbackObject_External<FRewindNativeInternalProbe>(Log, NativeInternalId, static_cast<int16>(0));
		FRewindNativeExternalProbe* NativeExternal = Solver->CreateAndRegisterSimCallbackObject_External<FRewindNativeExternalProbe>(Log, NativeExternalId, static_cast<int16>(0));
		Fixture.TickFrames(2);

		Log->ClearCalls();
		const int32 NumFrames = 10;
		const int32 FrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld());
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			Forwarded->ProduceInput_External();
			NativeInternal->ProduceInput_External();
			NativeExternal->ProduceInput_External();
			Fixture.TickFrames(1);
		}
		const int32 NumSolverSteps = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld()) - FrameBefore;
		LogValue(TEXT("SolverSteps"), NumSolverSteps);
		LogValue(TEXT("ForwardedInternalCalls"), Log->NumInternalCalls(ForwardedId));
		LogValue(TEXT("NativeInternalCalls"), Log->NumInternalCalls(NativeInternalId));
		LogValue(TEXT("ForwardedExternalCalls"), Log->NumExternalCalls(ForwardedId));
		LogValue(TEXT("NativeExternalCalls"), Log->NumExternalCalls(NativeExternalId));

		Check(TEXT("U-CBK-02.2"), Log->NumInternalCalls(ForwardedId) == NumSolverSteps && Log->MaxInternalCallsInOneStep(ForwardedId) == 1,
			FString::Printf(TEXT("a Rewind callback without the native option got %d ProcessInputs_Internal calls in %d steps, at most %d in one step; expected one per step"), Log->NumInternalCalls(ForwardedId), NumSolverSteps, Log->MaxInternalCallsInOneStep(ForwardedId)));
		Check(TEXT("U-CBK-02.3"), Log->NumInternalCalls(NativeInternalId) == NumSolverSteps && Log->MaxInternalCallsInOneStep(NativeInternalId) == 1,
			FString::Printf(TEXT("a Rewind callback with ProcessInputsInternal got %d ProcessInputs_Internal calls in %d steps, at most %d in one step; expected one per step"), Log->NumInternalCalls(NativeInternalId), NumSolverSteps, Log->MaxInternalCallsInOneStep(NativeInternalId)));
		Check(TEXT("U-CBK-02.4"), Log->NumExternalCalls(ForwardedId) == NumSolverSteps && Log->MaxExternalCallsInOneStep(ForwardedId) == 1,
			FString::Printf(TEXT("a Rewind callback without the native option got %d ProcessInputs_External calls in %d steps, at most %d in one step; expected one per step"), Log->NumExternalCalls(ForwardedId), NumSolverSteps, Log->MaxExternalCallsInOneStep(ForwardedId)));
		Check(TEXT("U-CBK-02.5"), Log->NumExternalCalls(NativeExternalId) == NumSolverSteps && Log->MaxExternalCallsInOneStep(NativeExternalId) == 1,
			FString::Printf(TEXT("a Rewind callback with ProcessInputsExternal got %d ProcessInputs_External calls in %d steps, at most %d in one step; expected one per step"), Log->NumExternalCalls(NativeExternalId), NumSolverSteps, Log->MaxExternalCallsInOneStep(NativeExternalId)));

		Solver->UnregisterAndFreeSimCallbackObject_External(Forwarded);
		Solver->UnregisterAndFreeSimCallbackObject_External(NativeInternal);
		Solver->UnregisterAndFreeSimCallbackObject_External(NativeExternal);
		Fixture.TickFrames(2);
	});

	Case(TEXT("U-CBK-03 TriggerRewindIfNeeded takes the minimum of the valid frames"), [this]()
	{
		Chaos::FPhysicsSolver* Solver = SetUpSolver(/*bOwnerWorld*/ true);
		if (Solver == nullptr || !Check(TEXT("U-CBK-03.1"), Solver->GetRewindCallback() != nullptr, TEXT("the owner's solver has no rewind callback")))
		{
			return;
		}

		/** Both at the highest order: they land next to each other behind every other rewindable callback of the world, in creation order. */
		const FProbeLogRef Log = MakeShared<FProbeLog, ESPMode::ThreadSafe>();
		FRewindProbe* First = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, 0, MAX_int16);
		FRewindProbe* Second = Solver->CreateAndRegisterSimCallbackObject_External<FRewindProbe>(Log, 1, MAX_int16);
		Fixture.TickFrames(20);

		/** Asked on the physics thread, outside the solver's own question, so no rewind follows from the answers. */
		Solver->EnqueueCommandImmediate([Log, Solver]()
		{
			const Chaos::FRewindData* RewindData = Solver->GetRewindData();
			const int32 LastStep = (RewindData ? RewindData->CurrentFrame() : Solver->GetCurrentFrame()) - 1;
			const int32 Newer = LastStep - 2;
			const int32 Older = LastStep - 5;
			const FRewindQuery Queries[] = {
				{ Newer, Newer }, { Older, Older }, { Newer, INDEX_NONE }, { INDEX_NONE, Newer }, { Newer, Older }, { Older, Newer }, { INDEX_NONE, INDEX_NONE },
			};
			Log->RunRewindQueries(*Solver->GetRewindCallback(), LastStep, Queries);
		});
		Fixture.TickFrames(1);

		if (!Check(TEXT("U-CBK-03.2"), Log->GetNumRewindQueries() == 7, FString::Printf(TEXT("the physics thread answered %d of 7 rewind questions"), Log->GetNumRewindQueries())))
		{
			return;
		}
		const int32 Newer = Log->GetRewindLastStep() - 2;
		const int32 Older = Log->GetRewindLastStep() - 5;
		LogValue(TEXT("LastStep"), Log->GetRewindLastStep());
		LogValue(TEXT("HasRewindData"), FNetPhysFixture::HasRewindData(Fixture.GetClientWorld(0)) ? 1.0 : 0.0);
		LogValue(TEXT("ResultFrameNone"), Log->GetRewindResult(2));
		LogValue(TEXT("ResultNoneFrame"), Log->GetRewindResult(3));

		Check(TEXT("U-CBK-03.3"), Log->GetRewindResult(0) == Newer && Log->GetRewindResult(1) == Older,
			FString::Printf(TEXT("both callbacks asking for one frame: got %d for frame %d and %d for frame %d, so these frames are not usable to judge the rule"), Log->GetRewindResult(0), Newer, Log->GetRewindResult(1), Older));
		Check(TEXT("U-CBK-03.4"), Log->GetRewindResult(2) == Newer,
			FString::Printf(TEXT("(frame %d, none) gave %d, expected the one valid frame %d"), Newer, Log->GetRewindResult(2), Newer));
		Check(TEXT("U-CBK-03.5"), Log->GetRewindResult(3) == Newer,
			FString::Printf(TEXT("(none, frame %d) gave %d, expected the one valid frame %d"), Newer, Log->GetRewindResult(3), Newer));
		Check(TEXT("U-CBK-03.6"), Log->GetRewindResult(4) == Older && Log->GetRewindResult(5) == Older,
			FString::Printf(TEXT("(frame %d, frame %d) gave %d and the reverse order gave %d, expected the smaller frame %d both times"), Newer, Older, Log->GetRewindResult(4), Log->GetRewindResult(5), Older));
		Check(TEXT("U-CBK-03.7"), Log->GetRewindResult(6) == INDEX_NONE,
			FString::Printf(TEXT("(none, none) gave %d, expected no rewind"), Log->GetRewindResult(6)));

		Solver->UnregisterAndFreeSimCallbackObject_External(First);
		Solver->UnregisterAndFreeSimCallbackObject_External(Second);
		Fixture.TickFrames(2);
	});
}

Chaos::FPhysicsSolver* FNetPhysUnitCallbackSpec::SetUpSolver(bool bOwnerWorld)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(FNetPhysCaseContext())))
	{
		return nullptr;
	}
	UWorld* World = bOwnerWorld ? Fixture.GetClientWorld(0) : Fixture.GetServerWorld();
	FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
	return Scene ? Scene->GetSolver() : nullptr;
}

void FNetPhysUnitCallbackSpec::SnapshotRegistered(Chaos::FPhysicsSolver* Solver, const UE::NetPhysics::Tests::Private::UnitCallback::FProbeLogRef& Log)
{
	/** The engine itself reads the solver's rewind callback as this type; the list belongs to the physics thread. */
	Solver->EnqueueCommandImmediate([Log, Solver]()
	{
		const FNetworkPhysicsCallback* Callback = static_cast<const FNetworkPhysicsCallback*>(Solver->GetRewindCallback());
		Log->SnapshotRegistered(Callback->RewindableCallbackObjects);
	});
	Fixture.TickFrames(1);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
