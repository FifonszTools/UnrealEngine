// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/CriticalSection.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestLog.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "RewindData.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathInputCount
{
	static constexpr int32 OwnerClient = 0;
	static constexpr float HeldMove = 1.0f;
	/** The 16 of the formula: the most inputs one message carries. */
	static constexpr uint16 MaxInputsInMessage = 16;
	/** The count the physics thread half starts from, whatever the redundant inputs setting is. */
	static constexpr uint16 InitialPhysicsThreadCount = 3;
	static constexpr int32 RedundantInputs = 4;
	static constexpr int32 MaxLatencyTicks = 3;

	/** What the scaling reads on one server step, read when the step's solve is done, where the component runs it. */
	struct FServerStep
	{
		int32 Frame = INDEX_NONE;
		double SolverSeconds = 0.0;
		double StepSeconds = 0.0;
		int32 NewestInputFrame = INDEX_NONE;
		bool bHasInputHistory = false;
	};

	/** The steps of one probe, written by the physics thread during a step and read by the case between steps. */
	class FStepLog
	{
	public:
		void Add(const FServerStep& Step)
		{
			FScopeLock ScopeLock(&Lock);
			Steps.Add(Step);
		}

		int32 Num() const
		{
			FScopeLock ScopeLock(&Lock);
			return Steps.Num();
		}

		FServerStep Get(int32 Index) const
		{
			FScopeLock ScopeLock(&Lock);
			return Steps.IsValidIndex(Index) ? Steps[Index] : FServerStep();
		}

	private:
		mutable FCriticalSection Lock;
		TArray<FServerStep> Steps;
	};

	using FStepLogRef = TSharedRef<FStepLog, ESPMode::ThreadSafe>;

	/** Reads the public inputs of the scaling on every server step, after the solve. */
	class FCountProbe : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PostSolve)>
	{
	public:
		FCountProbe(const FStepLogRef& InLog, UNetworkPhysicsComponent* InComponent)
			: Log(InLog)
			, Component(InComponent)
		{
		}

		virtual FName GetFNameForStatId() const override
		{
			return FName(TEXT("NetPhysUnitMathInputCountProbe"));
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
		}

		virtual void OnPostSolve_Internal() override
		{
			Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
			const TSharedPtr<Chaos::FBaseRewindHistory>& InputHistory = Component->GetInputHistory_Internal();

			FServerStep Step;
			Step.Frame = RigidsSolver->GetCurrentFrame();
			Step.SolverSeconds = RigidsSolver->GetSolverTime();
			Step.StepSeconds = RigidsSolver->GetAsyncDeltaTime();
			Step.bHasInputHistory = InputHistory.IsValid();
			Step.NewestInputFrame = InputHistory.IsValid() ? InputHistory->GetLatestFrame() : INDEX_NONE;
			Log->Add(Step);
		}

		FStepLogRef Log;
		/** The game thread half; it outlives the probe, which the case unregisters before the worlds go. */
		UNetworkPhysicsComponent* Component = nullptr;
	};

	/** The console variables of the row as the case sets them. */
	struct FCountConfig
	{
		bool bEnabled = true;
		float IncreaseSeconds = 2.0f;
		float DecreaseSeconds = 10.0f;
		float MaxInputsPercent = 0.1f;
		int32 MinInputs = 2;
		float IncreaseAverageMultiplier = 0.2f;
		float DecreaseAverageMultiplier = 0.1f;
	};

	/** The settings in force from one server step on. */
	struct FCountEpoch
	{
		int32 FromStep = 0;
		FCountConfig Config;
	};

	/** What the game thread read after one fixture tick. */
	struct FCountTick
	{
		int32 NumSteps = 0;
		int32 ObservedCount = INDEX_NONE;
	};

	struct FCountStepResult
	{
		int32 Count = 0;
		int32 Cap = 0;
		bool bHole = false;
		bool bIncrease = false;
		bool bCappedBelowIncrement = false;
		bool bCappedBelowCountBefore = false;
		bool bDecreaseAttempt = false;
		bool bVisibleDecrease = false;
		bool bFlooredByMinInputs = false;
		bool bFlooredByAverage = false;
		bool bDisabled = false;
	};

	/** The scaling as rows DYN-1..4 state it, in the arithmetic types of the component. */
	class FCountModel
	{
	public:
		explicit FCountModel(uint16 InDefaultCount)
			: DefaultCount(InDefaultCount)
		{
		}

		FCountStepResult Step(const FServerStep& Read, bool bAppliedInputAltered, const FCountConfig& Config)
		{
			FCountStepResult Result;
			/** A hole: the input applied on the step was made up by the server although a newer input was already there. */
			Result.bHole = Read.bHasInputHistory && bAppliedInputAltered && Read.Frame < Read.NewestInputFrame;
			NumHoles += Result.bHole ? 1 : 0;
			Result.Count = Count;
			if (!Read.bHasInputHistory)
			{
				return Result;
			}
			if (!Config.bEnabled)
			{
				Count = DefaultCount;
				Result.Count = Count;
				Result.bDisabled = true;
				return Result;
			}

			const float SecondsSinceChange = static_cast<float>(Read.SolverSeconds - static_cast<double>(SecondsOfLastChange));
			if (NumHoles > 0)
			{
				if (SecondsSinceChange > Config.IncreaseSeconds)
				{
					const uint16 CountBefore = Count;
					const int32 MaxScalable = FMath::CeilToInt32(static_cast<double>(Config.MaxInputsPercent) / Read.StepSeconds);
					const uint16 Cap = FMath::Min(MaxInputsInMessage, static_cast<uint16>(MaxScalable));
					++Count;
					Average += (static_cast<float>(Count) - Average) * Config.IncreaseAverageMultiplier;
					Result.bCappedBelowIncrement = Count > Cap;
					Result.bCappedBelowCountBefore = CountBefore > Cap;
					Count = FMath::Min(Count, Cap);
					SecondsOfLastChange = static_cast<float>(Read.SolverSeconds);
					NumHoles = 0;
					Result.bIncrease = true;
					Result.Cap = Cap;
				}
			}
			else if (SecondsSinceChange > Config.DecreaseSeconds)
			{
				const uint16 CountBefore = Count;
				--Count;
				Average += (static_cast<float>(Count) - Average) * Config.DecreaseAverageMultiplier;
				const int32 MinScalable = FMath::Max(1, Config.MinInputs);
				const int32 RoundedAverage = FMath::RoundToInt(Average);
				const uint16 Floor = static_cast<uint16>(FMath::Max(RoundedAverage, MinScalable));
				Result.bFlooredByAverage = Count < Floor && RoundedAverage > MinScalable;
				Result.bFlooredByMinInputs = Count < Floor && RoundedAverage <= MinScalable;
				Count = FMath::Max(Count, Floor);
				SecondsOfLastChange = static_cast<float>(Read.SolverSeconds);
				Result.bDecreaseAttempt = true;
				Result.bVisibleDecrease = Count < CountBefore;
			}
			Result.Count = Count;
			return Result;
		}

	private:
		uint16 DefaultCount = InitialPhysicsThreadCount;
		uint16 Count = InitialPhysicsThreadCount;
		float Average = 0.0f;
		float SecondsOfLastChange = 0.0f;
		int32 NumHoles = 0;
	};

	/** What the model made of the recorded steps, and how the counts the game thread read compare with it. */
	struct FCountRun
	{
		int32 NumSteps = 0;
		int32 FirstSendStep = INDEX_NONE;
		int32 FirstCountSent = INDEX_NONE;
		int32 NumHoles = 0;
		int32 NumIncreases = 0;
		int32 NumVisibleIncreases = 0;
		int32 NumCappedBelowIncrement = 0;
		int32 NumCappedBelowCountBefore = 0;
		int32 LastCapThatBound = 0;
		int32 NumDecreaseAttempts = 0;
		int32 NumVisibleDecreases = 0;
		int32 NumFlooredByMinInputs = 0;
		int32 NumFlooredByAverage = 0;
		int32 NumDisabledSteps = 0;
		int32 MaxCount = 0;
		/** Fixture ticks from a step to the tick whose game thread read shows the step's count; the one value that fits best. */
		int32 LatencyTicks = INDEX_NONE;
		int32 NumTicksCompared = 0;
		int32 NumMismatches = MAX_int32;
		int32 FirstMismatchTick = INDEX_NONE;
		int32 FirstMismatchObserved = INDEX_NONE;
		int32 FirstMismatchExpected = INDEX_NONE;
	};

	static FCountRun EvaluateRun(const FStepLog& Log, const TArray<FCountEpoch>& Epochs, const TArray<FCountTick>& Ticks, const TArray<FNetPhysPawnCallbackRow>& ServerRows, int32 GameThreadDefaultCount)
	{
		TMap<int32, uint8> AppliedFlagsByFrame;
		for (int32 RowIndex = 0; RowIndex < ServerRows.Num(); ++RowIndex)
		{
			const FNetPhysPawnCallbackRow& Row = ServerRows[RowIndex];
			if (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim)
			{
				AppliedFlagsByFrame.Add(Row.LocalFrame, Row.Flags);
			}
		}

		FCountRun Run;
		Run.NumSteps = Log.Num();
		FCountModel Model(static_cast<uint16>(GameThreadDefaultCount));
		TArray<int32> CountAfterStep;
		CountAfterStep.Reserve(Run.NumSteps);
		int32 EpochIndex = 0;
		int32 PreviousCount = InitialPhysicsThreadCount;
		for (int32 StepIndex = 0; StepIndex < Run.NumSteps; ++StepIndex)
		{
			while (Epochs.IsValidIndex(EpochIndex + 1) && Epochs[EpochIndex + 1].FromStep <= StepIndex)
			{
				++EpochIndex;
			}
			const FServerStep Read = Log.Get(StepIndex);
			const uint8* AppliedFlags = AppliedFlagsByFrame.Find(Read.Frame);
			const bool bAltered = AppliedFlags != nullptr && (*AppliedFlags & 2) != 0;
			const FCountStepResult Result = Model.Step(Read, bAltered, Epochs.IsValidIndex(EpochIndex) ? Epochs[EpochIndex].Config : FCountConfig());
			CountAfterStep.Add(Result.Count);

			if (Read.bHasInputHistory && Run.FirstSendStep == INDEX_NONE)
			{
				Run.FirstSendStep = StepIndex;
				Run.FirstCountSent = Result.Count;
			}
			Run.NumHoles += Result.bHole ? 1 : 0;
			Run.NumIncreases += Result.bIncrease ? 1 : 0;
			Run.NumVisibleIncreases += (Result.bIncrease && Result.Count > PreviousCount) ? 1 : 0;
			Run.NumCappedBelowIncrement += Result.bCappedBelowIncrement ? 1 : 0;
			Run.NumCappedBelowCountBefore += Result.bCappedBelowCountBefore ? 1 : 0;
			Run.LastCapThatBound = Result.bCappedBelowIncrement ? Result.Cap : Run.LastCapThatBound;
			Run.NumDecreaseAttempts += Result.bDecreaseAttempt ? 1 : 0;
			Run.NumVisibleDecreases += Result.bVisibleDecrease ? 1 : 0;
			Run.NumFlooredByMinInputs += Result.bFlooredByMinInputs ? 1 : 0;
			Run.NumFlooredByAverage += Result.bFlooredByAverage ? 1 : 0;
			Run.NumDisabledSteps += Result.bDisabled ? 1 : 0;
			Run.MaxCount = FMath::Max(Run.MaxCount, Result.Count);
			if (Result.bHole || Result.bIncrease || Result.bDecreaseAttempt || Result.Count != PreviousCount)
			{
				UE_LOGF(LogNetPhysicsTests, Log, "InputCountModel Step=%d Frame=%d Seconds=%.4f Newest=%d Count=%d Hole=%d Increase=%d Cap=%d Decrease=%d FlooredByMin=%d FlooredByAverage=%d Disabled=%d",
					StepIndex, Read.Frame, Read.SolverSeconds, Read.NewestInputFrame, Result.Count, Result.bHole ? 1 : 0, Result.bIncrease ? 1 : 0, Result.Cap, Result.bDecreaseAttempt ? 1 : 0, Result.bFlooredByMinInputs ? 1 : 0, Result.bFlooredByAverage ? 1 : 0, Result.bDisabled ? 1 : 0);
			}
			PreviousCount = Result.Count;
		}

		int32 PreviousObserved = INDEX_NONE;
		for (int32 TickIndex = 0; TickIndex < Ticks.Num(); ++TickIndex)
		{
			if (Ticks[TickIndex].ObservedCount != PreviousObserved)
			{
				UE_LOGF(LogNetPhysicsTests, Log, "InputCountObserved Tick=%d Steps=%d Count=%d", TickIndex, Ticks[TickIndex].NumSteps, Ticks[TickIndex].ObservedCount);
			}
			PreviousObserved = Ticks[TickIndex].ObservedCount;
		}

		for (int32 Latency = 0; Latency <= MaxLatencyTicks; ++Latency)
		{
			int32 NumCompared = 0;
			int32 NumMismatches = 0;
			int32 FirstMismatchTick = INDEX_NONE;
			int32 FirstMismatchObserved = INDEX_NONE;
			int32 FirstMismatchExpected = INDEX_NONE;
			for (int32 TickIndex = 0; TickIndex < Ticks.Num(); ++TickIndex)
			{
				/** The newest step whose output the game thread has taken by this tick; before the first output it holds its own default. */
				const int32 StepIndex = TickIndex >= Latency ? Ticks[TickIndex - Latency].NumSteps - 1 : INDEX_NONE;
				const int32 Expected = (Run.FirstSendStep != INDEX_NONE && StepIndex >= Run.FirstSendStep && CountAfterStep.IsValidIndex(StepIndex)) ? CountAfterStep[StepIndex] : GameThreadDefaultCount;
				++NumCompared;
				if (Ticks[TickIndex].ObservedCount != Expected)
				{
					++NumMismatches;
					if (FirstMismatchTick == INDEX_NONE)
					{
						FirstMismatchTick = TickIndex;
						FirstMismatchObserved = Ticks[TickIndex].ObservedCount;
						FirstMismatchExpected = Expected;
					}
				}
			}
			if (NumMismatches < Run.NumMismatches)
			{
				Run.LatencyTicks = Latency;
				Run.NumTicksCompared = NumCompared;
				Run.NumMismatches = NumMismatches;
				Run.FirstMismatchTick = FirstMismatchTick;
				Run.FirstMismatchObserved = FirstMismatchObserved;
				Run.FirstMismatchExpected = FirstMismatchExpected;
			}
		}
		return Run;
	}

	/** The pawn, the probe and what the case recorded. */
	struct FCountScenario
	{
		FNetPhysBodyId Pawn;
		Chaos::FPhysicsSolver* ServerSolver = nullptr;
		FCountProbe* Probe = nullptr;
		TSharedPtr<FStepLog, ESPMode::ThreadSafe> Log;
		TWeakObjectPtr<UNetworkPhysicsComponent> ServerComponent;
		TArray<FCountEpoch> Epochs;
		TArray<FCountTick> Ticks;
		int32 GameThreadDefaultCount = INDEX_NONE;
		int32 IdBase = 0;
	};

	static ANetPhysTestPawn* FindPawn(UWorld* World)
	{
		if (World == nullptr)
		{
			return nullptr;
		}
		TActorIterator<ANetPhysTestPawn> It(World);
		return It ? *It : nullptr;
	}

	/** The count is a replicated property without a getter, read as replication reads it. */
	static int32 ReadInputsToNetworkOwner(const UNetworkPhysicsComponent* Component)
	{
		const FUInt16Property* Property = FindFProperty<FUInt16Property>(UNetworkPhysicsComponent::StaticClass(), TEXT("InputsToNetwork_Owner"));
		return (Property != nullptr && Component != nullptr) ? static_cast<int32>(Property->GetPropertyValue_InContainer(Component)) : INDEX_NONE;
	}
}

/** Unit.Math, dynamic input count: the number of inputs the server asks the owner to send, against the scaling formula, driven by lost input packets. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathInputCountSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The whole script at one physics rate; the ids of its checks start at IdBase. */
	void RunAtRate(int32 StepsPerSecond, int32 IdBase);
	bool CheckAt(const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 Id, bool bCondition, const FString& Message);
	/** Sets the fixture up on the Actor host at the rate, with Config in force before the pawn spawns, and ticks until the owner drives the pawn. */
	bool SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 StepsPerSecond, const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountConfig& Config);
	void ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario);
	/** Sets the row's console variables; they are in force from the server's next step. */
	void SetConfig(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountConfig& Config);
	/** Ticks one frame at a time and reads the server's count after each. */
	void TickAndObserve(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 NumFrames);
	bool TickAndObserveUntil(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, TFunctionRef<bool()> Predicate, int32 MaxFrames);
	/** Loses everything the owner sends for NumFrames ticks. */
	void DropOwnerPackets(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 NumFrames);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathInputCountSpec)

void FNetPhysUnitMathInputCountSpec::Define()
{
	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-02 Dynamic input count at 30 Hz.ByBehaviour"), [this]()
	{
		RunAtRate(30, 0);
	});

	Case(TEXT("U-MAT-02 Dynamic input count at 60 Hz.ByBehaviour"), [this]()
	{
		RunAtRate(60, 20);
	});

	Case(TEXT("U-MAT-02 Dynamic input count at 120 Hz.ByBehaviour"), [this]()
	{
		RunAtRate(120, 40);
	});
}

void FNetPhysUnitMathInputCountSpec::RunAtRate(int32 StepsPerSecond, int32 IdBase)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputCount;

	FCountScenario Scenario;
	Scenario.IdBase = IdBase;
	ON_SCOPE_EXIT
	{
		ShutDownScenario(Scenario);
	};

	/** Intervals between two multiples of the step, so that a change falls on one step whatever the rounding of the time. */
	const float StepSeconds = 1.0f / static_cast<float>(StepsPerSecond);
	const float ShortDecreaseSeconds = 10.5f * StepSeconds;
	const int32 StepsBetweenDecreases = 11;
	const float NoDecreaseSeconds = 100000.0f;
	FCountConfig Config;
	Config.IncreaseSeconds = 4.5f * StepSeconds;
	/** No decrease while the pawn comes up, so the first count the physics thread puts out is the one it starts from. */
	Config.DecreaseSeconds = NoDecreaseSeconds;
	if (!SetUpScenario(Scenario, StepsPerSecond, Config))
	{
		return;
	}

	/** No loss: the count drops to the floor of the minimum inputs and stays over several intervals. */
	Config.DecreaseSeconds = ShortDecreaseSeconds;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 6 * StepsBetweenDecreases);
	Config.MinInputs = 1;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 3 * StepsBetweenDecreases);
	Config.MinInputs = 0;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 2 * StepsBetweenDecreases);

	/** Bursts of lost input packets leave holes in the server's buffer; no decrease in between. */
	Config.DecreaseSeconds = NoDecreaseSeconds;
	SetConfig(Scenario, Config);
	for (int32 BurstIndex = 0; BurstIndex < 3; ++BurstIndex)
	{
		DropOwnerPackets(Scenario, 6);
		TickAndObserve(Scenario, 60);
	}

	/** A cap below the count the bursts reached. */
	Config.MaxInputsPercent = 0.02f;
	SetConfig(Scenario, Config);
	DropOwnerPackets(Scenario, 8);
	TickAndObserve(Scenario, 60);

	/** The running average follows an increase at once, then holds the decrease back until it has decayed. */
	Config.MaxInputsPercent = 0.1f;
	Config.IncreaseAverageMultiplier = 1.0f;
	Config.DecreaseAverageMultiplier = 0.5f;
	SetConfig(Scenario, Config);
	DropOwnerPackets(Scenario, 8);
	TickAndObserve(Scenario, 30);
	Config.DecreaseSeconds = ShortDecreaseSeconds;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 6 * StepsBetweenDecreases);

	Config.bEnabled = false;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 6);
	Config.bEnabled = true;
	SetConfig(Scenario, Config);
	TickAndObserve(Scenario, 2 * StepsBetweenDecreases);

	const FCountRun Run = EvaluateRun(*Scenario.Log, Scenario.Epochs, Scenario.Ticks, Fixture.GetHost().GetPawnCallbackRows(Scenario.Pawn, FNetPhysFixture::ServerWorldIndex), Scenario.GameThreadDefaultCount);
	const double RatioAtDefault = static_cast<double>(0.1f) / static_cast<double>(Fixture.GetStepSeconds());
	const double RatioAtLowCap = static_cast<double>(0.02f) / static_cast<double>(Fixture.GetStepSeconds());
	const int32 ExpectedLowCap = FMath::Min(static_cast<int32>(MaxInputsInMessage), FMath::CeilToInt32(RatioAtLowCap));
	LogValue(TEXT("Steps"), Run.NumSteps);
	LogValue(TEXT("Ticks"), Scenario.Ticks.Num());
	LogValue(TEXT("LatencyTicks"), Run.LatencyTicks);
	LogValue(TEXT("Holes"), Run.NumHoles);
	LogValue(TEXT("Increases"), Run.NumIncreases);
	LogValue(TEXT("VisibleIncreases"), Run.NumVisibleIncreases);
	LogValue(TEXT("CappedIncreases"), Run.NumCappedBelowIncrement);
	LogValue(TEXT("DecreaseAttempts"), Run.NumDecreaseAttempts);
	LogValue(TEXT("VisibleDecreases"), Run.NumVisibleDecreases);
	LogValue(TEXT("FlooredByMinInputs"), Run.NumFlooredByMinInputs);
	LogValue(TEXT("FlooredByAverage"), Run.NumFlooredByAverage);
	LogValue(TEXT("MaxCount"), Run.MaxCount);
	LogValue(TEXT("CapRatioAtDefaultPercent"), RatioAtDefault);
	LogValue(TEXT("Mismatches"), Run.NumMismatches);

	CheckAt(Scenario, 4, Scenario.GameThreadDefaultCount == RedundantInputs + 1,
		FString::Printf(TEXT("before the physics thread put out a count the server's component holds %d, expected the %d redundant inputs plus one"), Scenario.GameThreadDefaultCount, RedundantInputs));
	CheckAt(Scenario, 5, Run.FirstSendStep != INDEX_NONE && Run.FirstCountSent == InitialPhysicsThreadCount && Run.NumVisibleDecreases >= 2 && Run.NumFlooredByMinInputs >= 3,
		FString::Printf(TEXT("the script has to start from the physics thread's own count and decrease without loss: the first count put out is %d (expected %d, not the component's %d), %d decreases showed (2 or more) and %d attempts were held at the minimum (3 or more)"),
			Run.FirstCountSent, InitialPhysicsThreadCount, Scenario.GameThreadDefaultCount, Run.NumVisibleDecreases, Run.NumFlooredByMinInputs));
	CheckAt(Scenario, 6, Run.NumHoles >= 1 && Run.NumVisibleIncreases >= 2,
		FString::Printf(TEXT("the script has to increase on holes: the lost packets left %d holes (1 or more) and %d increases showed (2 or more)"), Run.NumHoles, Run.NumVisibleIncreases));
	CheckAt(Scenario, 7, Run.NumCappedBelowCountBefore >= 1 && Run.LastCapThatBound >= 1,
		FString::Printf(TEXT("the script has to reach the cap: %d increases were cut to the cap, %d of them from a count above it (1 or more); the last cap that bound is %d, and min(16, ceil(0.02 / step)) is %d at this rate"),
			Run.NumCappedBelowIncrement, Run.NumCappedBelowCountBefore, Run.LastCapThatBound, ExpectedLowCap));
	CheckAt(Scenario, 8, Run.NumFlooredByAverage >= 1,
		FString::Printf(TEXT("the script has to hold a decrease at the rounded running average: %d attempts were (1 or more)"), Run.NumFlooredByAverage));
	CheckAt(Scenario, 9, Run.NumDisabledSteps >= 1,
		FString::Printf(TEXT("the script has to run steps with the scaling disabled: %d did (1 or more)"), Run.NumDisabledSteps));
	CheckAt(Scenario, 10, Run.NumMismatches == 0 && Run.NumTicksCompared == Scenario.Ticks.Num() && Run.NumTicksCompared > 0,
		FString::Printf(TEXT("the count the server's component holds differs from the formula on %d of %d ticks (none expected), first on tick %d where it is %d and the formula gives %d; the formula follows %d steps with %d holes, %d increases (%d cut to the cap) and %d decrease attempts, read %d ticks after the step"),
			Run.NumMismatches, Run.NumTicksCompared, Run.FirstMismatchTick, Run.FirstMismatchObserved, Run.FirstMismatchExpected, Run.NumSteps, Run.NumHoles, Run.NumIncreases, Run.NumCappedBelowIncrement, Run.NumDecreaseAttempts, Run.LatencyTicks));
}

bool FNetPhysUnitMathInputCountSpec::CheckAt(const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 Id, bool bCondition, const FString& Message)
{
	return Check(*FString::Printf(TEXT("U-MAT-02.%d"), Scenario.IdBase + Id), bCondition, Message);
}

bool FNetPhysUnitMathInputCountSpec::SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 StepsPerSecond, const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountConfig& Config)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputCount;

	/** The engine's network physics component is what the Actor host puts on its pawn, so the case names that host. */
	FNetPhysCaseContext Context;
	Context.Host = GetActorHostName();
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / static_cast<float>(StepsPerSecond);
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}

	/** Another default than the physics thread's start of 3, so the two can be told apart. */
	const bool bRedundantInputsSet = Fixture.GetSettings().SetInt(TEXT("np2.Resim.RedundantInputs"), RedundantInputs);
	SetConfig(Scenario, Config);

	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Scenario.Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);

	/** The probe registers before the server's first step with the pawn, so the formula follows the component from its first step. */
	UWorld* ServerWorld = Fixture.GetServerWorld();
	ANetPhysTestPawn* ServerPawn = FindPawn(ServerWorld);
	UNetworkPhysicsComponent* Component = ServerPawn ? ServerPawn->FindComponentByClass<UNetworkPhysicsComponent>() : nullptr;
	FPhysScene* Scene = ServerWorld ? ServerWorld->GetPhysicsScene() : nullptr;
	Scenario.ServerSolver = Scene ? Scene->GetSolver() : nullptr;
	if (!CheckAt(Scenario, 2, bRedundantInputsSet && Component != nullptr && Component->GetNetworkPhysicsComponent_Internal() != nullptr && Scenario.ServerSolver != nullptr,
		FString::Printf(TEXT("np2.Resim.RedundantInputs set (%d) and the server's pawn has a network physics component with a physics thread half (%d), expected both"), bRedundantInputsSet ? 1 : 0, Component != nullptr ? 1 : 0)))
	{
		return false;
	}
	const FStepLogRef Log = MakeShared<FStepLog, ESPMode::ThreadSafe>();
	Scenario.Log = Log;
	Scenario.ServerComponent = Component;
	Scenario.GameThreadDefaultCount = ReadInputsToNetworkOwner(Component);
	Scenario.Probe = Scenario.ServerSolver->CreateAndRegisterSimCallbackObject_External<FCountProbe>(Log, Component);

	const FNetPhysBodyId Pawn = Scenario.Pawn;
	const bool bSynced = TickAndObserveUntil(Scenario, [this]()
	{
		bool bAllAssigned = Fixture.NumClients() > 0;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			bAllAssigned &= Fixture.IsTickOffsetAssigned(ClientIndex);
		}
		return bAllAssigned;
	}, 1200);
	const bool bControlled = bSynced && TickAndObserveUntil(Scenario, [this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 480);
	if (!CheckAt(Scenario, 3, bSynced && bControlled, FString::Printf(TEXT("every client has its tick offset (%d) and the owner controls the pawn locally (%d), expected both"), bSynced ? 1 : 0, bControlled ? 1 : 0)))
	{
		return false;
	}
	TickAndObserve(Scenario, 30);
	Host.SetPawnMoveInput(Scenario.Pawn, FVector2D(HeldMove, 0.0));
	TickAndObserve(Scenario, 30);
	return true;
}

void FNetPhysUnitMathInputCountSpec::ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario)
{
	Fixture.SetDropPackets(UE::NetPhysics::Tests::FNetPhysFixture::GetClientWorldIndex(UE::NetPhysics::Tests::Private::UnitMathInputCount::OwnerClient), false);
	if (Scenario.ServerSolver != nullptr && Scenario.Probe != nullptr)
	{
		Scenario.ServerSolver->UnregisterAndFreeSimCallbackObject_External(Scenario.Probe);
	}
	Scenario.Probe = nullptr;
	/** The probe is freed on the physics thread's next step, while the component it reads still exists. */
	Fixture.TickFrames(2);
}

void FNetPhysUnitMathInputCountSpec::SetConfig(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountConfig& Config)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputCount;

	FScopedNetPhysicsSettings& Settings = Fixture.GetSettings();
	bool bSet = Settings.SetInt(TEXT("np2.Resim.DynamicInputReplicationScaling.Enabled"), Config.bEnabled ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputReplicationScaling.IncreaseTimeInterval"), Config.IncreaseSeconds);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputReplicationScaling.DecreaseTimeInterval"), Config.DecreaseSeconds);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputReplicationScaling.MaxInputsPercent"), Config.MaxInputsPercent);
	bSet &= Settings.SetInt(TEXT("np2.Resim.DynamicInputReplicationScaling.MinInputs"), Config.MinInputs);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputReplicationScaling.IncreaseAverageMultiplier"), Config.IncreaseAverageMultiplier);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputReplicationScaling.DecreaseAverageMultiplier"), Config.DecreaseAverageMultiplier);
	CheckAt(Scenario, 1, bSet, FString::Printf(TEXT("the console variables of the row could not all be set: %s"), *FString::Join(Settings.GetErrors(), TEXT("; "))));

	FCountEpoch Epoch;
	Epoch.FromStep = Scenario.Log.IsValid() ? Scenario.Log->Num() : 0;
	Epoch.Config = Config;
	Scenario.Epochs.Add(Epoch);
}

void FNetPhysUnitMathInputCountSpec::TickAndObserve(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputCount;

	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		FCountTick Tick;
		Tick.NumSteps = Scenario.Log.IsValid() ? Scenario.Log->Num() : 0;
		Tick.ObservedCount = ReadInputsToNetworkOwner(Scenario.ServerComponent.Get());
		Scenario.Ticks.Add(Tick);
	}
}

bool FNetPhysUnitMathInputCountSpec::TickAndObserveUntil(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, TFunctionRef<bool()> Predicate, int32 MaxFrames)
{
	for (int32 FrameIndex = 0; FrameIndex < MaxFrames; ++FrameIndex)
	{
		TickAndObserve(Scenario, 1);
		if (Predicate())
		{
			return true;
		}
	}
	return false;
}

void FNetPhysUnitMathInputCountSpec::DropOwnerPackets(UE::NetPhysics::Tests::Private::UnitMathInputCount::FCountScenario& Scenario, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputCount;

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Fixture.SetDropPackets(OwnerWorld, true);
	TickAndObserve(Scenario, NumFrames);
	Fixture.SetDropPackets(OwnerWorld, false);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
