// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/ChaosMarshallingManager.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/CriticalSection.h"
#include "Math/NumericLimits.h"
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

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer
{
	static constexpr int32 OwnerClient = 0;
	static constexpr float HeldMove = 1.0f;
	/** What the physics thread half starts its target and its running average from, in ms. */
	static constexpr float InitialTargetMs = 33.3f;
	static constexpr double ToleranceMs = 1.0e-3;
	static constexpr int32 MaxLatencyTicks = 3;

	/** What the buffer scaling reads on one server step, read when the step's solve is done, where the component runs it. */
	struct FServerStep
	{
		int32 Frame = INDEX_NONE;
		double StepSeconds = 0.0;
		int32 NewestInputFrame = INDEX_NONE;
		bool bHasInputHistory = false;
		/** The step's place in the game thread dispatch it belongs to, and the steps of that dispatch. */
		int32 IntervalStep = 0;
		int32 IntervalNumSteps = 1;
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

	/** Reads the public inputs of the buffer scaling on every server step, after the solve. */
	class FBufferProbe : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PostSolve)>
	{
	public:
		FBufferProbe(const FStepLogRef& InLog, UNetworkPhysicsComponent* InComponent)
			: Log(InLog)
			, Component(InComponent)
		{
		}

		virtual FName GetFNameForStatId() const override
		{
			return FName(TEXT("NetPhysUnitMathInputBufferProbe"));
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
			Step.StepSeconds = RigidsSolver->GetAsyncDeltaTime();
			Step.bHasInputHistory = InputHistory.IsValid();
			Step.NewestInputFrame = InputHistory.IsValid() ? InputHistory->GetLatestFrame() : INDEX_NONE;
			if (const Chaos::FPushPhysicsData* PushData = RigidsSolver->GetMarshallingManager().GetConsumerData_Internal())
			{
				Step.IntervalStep = PushData->IntervalStep;
				Step.IntervalNumSteps = PushData->IntervalNumSteps;
			}
			Log->Add(Step);
		}

		FStepLogRef Log;
		/** The game thread half; it outlives the probe, which the case unregisters before the worlds go. */
		UNetworkPhysicsComponent* Component = nullptr;
	};

	/** The console variables of the row as the case sets them. */
	struct FBufferConfig
	{
		bool bEnabled = true;
		float MinBufferMs = 17.0f;
		float MaxBufferMs = 90.0f;
		float AverageSeconds = 30.0f;
		float BumpUpMultiplier = 0.2f;
		bool bBumpOncePerDispatch = true;
		float ScaleUpMultiplier = 1.0f;
		float ScaleDownMinMultiplier = 0.01f;
		float ScaleDownMaxMultiplier = 0.1f;
	};

	/** The settings in force from one server step on. */
	struct FBufferEpoch
	{
		int32 FromStep = 0;
		FBufferConfig Config;
	};

	/** What the game thread read after one fixture tick. */
	struct FBufferTick
	{
		int32 NumSteps = 0;
		float ObservedTargetMs = 0.0f;
	};

	enum class EBufferRegime : uint8
	{
		/** The component has no input history yet, or the scaling is off: nothing is put out. */
		NoOutput,
		/** The newest input is behind the step: the target is put out unchanged. */
		NotSetUp,
		EmptyBump,
		EmptyNoOp,
		Low,
		TooLarge,
		Good,
		Num,
	};

	static const TCHAR* GetRegimeName(EBufferRegime Regime)
	{
		static const TCHAR* Names[] = { TEXT("NoOutput"), TEXT("NotSetUp"), TEXT("EmptyBump"), TEXT("EmptyNoOp"), TEXT("Low"), TEXT("TooLarge"), TEXT("Good"), TEXT("Num") };
		return Names[static_cast<int32>(Regime)];
	}

	struct FBufferStepResult
	{
		EBufferRegime Regime = EBufferRegime::NoOutput;
		float TargetMs = 0.0f;
		float AverageMs = 0.0f;
		float DynamicMinMs = 0.0f;
		int32 BufferSize = 0;
		bool bClampedToMin = false;
		bool bClampedToMax = false;
		/** The upper limit was the minimum plus two steps and not the maximum setting. */
		bool bMaxFromMin = false;
	};

	/** The scaling as rows DYN-7..12 state it, in the arithmetic types of the component. */
	class FBufferModel
	{
	public:
		FBufferStepResult Step(const FServerStep& Read, const FBufferConfig& Config)
		{
			FBufferStepResult Result;
			Result.Regime = StepRegime(Read, Config, Result);
			Result.TargetMs = TargetMs;
			Result.AverageMs = AverageMs;
			Result.DynamicMinMs = DynamicMinMs;
			return Result;
		}

	private:
		EBufferRegime StepRegime(const FServerStep& Read, const FBufferConfig& Config, FBufferStepResult& Result)
		{
			if (!Read.bHasInputHistory || !Config.bEnabled)
			{
				return EBufferRegime::NoOutput;
			}
			const float StepSeconds = static_cast<float>(Read.StepSeconds);
			Result.BufferSize = Read.NewestInputFrame - Read.Frame;
			if (FMath::IsNearlyZero(StepSeconds) || Result.BufferSize < 0)
			{
				return EBufferRegime::NotSetUp;
			}

			const float StepMs = StepSeconds * 1000.0f;
			const float MinMs = FMath::Max(Config.MinBufferMs, StepMs);
			const float MaxMs = FMath::Max(Config.MaxBufferMs, MinMs + (StepMs * 2.0f));
			const float BufferMs = static_cast<float>(Result.BufferSize) * StepMs;
			const float AverageOverSeconds = Config.AverageSeconds > 0.0f ? Config.AverageSeconds : 0.5f;
			const float AverageAlpha = FMath::Clamp(StepSeconds / (StepSeconds + AverageOverSeconds), 0.0f, 1.0f);
			AverageMs += (BufferMs - AverageMs) * AverageAlpha;
			const float GoodMs = MinMs + StepMs + DynamicMinMs;

			EBufferRegime Regime = EBufferRegime::Good;
			if (Result.BufferSize <= 0)
			{
				Regime = EBufferRegime::EmptyNoOp;
				if (!Config.bBumpOncePerDispatch || Read.IntervalStep == (Read.IntervalNumSteps - 1))
				{
					const float BumpUpMultiplier = Config.BumpUpMultiplier > 0.0f ? Config.BumpUpMultiplier : 0.25f;
					TargetMs += StepMs * BumpUpMultiplier;
					DynamicMinMs += (TargetMs - DynamicMinMs) * BumpUpMultiplier;
					Regime = EBufferRegime::EmptyBump;
				}
			}
			else if (BufferMs <= MinMs)
			{
				const float ScaleUpMultiplier = Config.ScaleUpMultiplier > 0.0f ? Config.ScaleUpMultiplier : 1.0f;
				TargetMs += (ScaleUpMultiplier * StepMs * StepSeconds);
				DynamicMinMs += (TargetMs - DynamicMinMs) * (ScaleUpMultiplier * StepSeconds);
				Regime = EBufferRegime::Low;
			}
			else if (BufferMs > GoodMs && AverageMs > GoodMs)
			{
				const float ScaleDownMinMultiplier = Config.ScaleDownMinMultiplier > 0.0f ? Config.ScaleDownMinMultiplier : 0.01f;
				const float ScaleDownMaxMultiplier = Config.ScaleDownMaxMultiplier > 0.0f ? Config.ScaleDownMaxMultiplier : 0.1f;
				const float OvershootMs = AverageMs - MinMs;
				const float OvershootAlpha = FMath::Clamp(OvershootMs / (MaxMs - MinMs), 0.0f, 1.0f);
				const float DecayRate = FMath::Lerp(ScaleDownMinMultiplier, ScaleDownMaxMultiplier, OvershootAlpha);
				TargetMs -= TargetMs * DecayRate * StepSeconds;
				Regime = EBufferRegime::TooLarge;
			}
			else
			{
				DynamicMinMs -= DynamicMinMs * StepSeconds;
			}

			Result.bClampedToMin = TargetMs < MinMs;
			Result.bClampedToMax = TargetMs > MaxMs;
			Result.bMaxFromMin = MaxMs > Config.MaxBufferMs;
			TargetMs = FMath::Clamp(TargetMs, MinMs, MaxMs);
			return Regime;
		}

		float TargetMs = InitialTargetMs;
		float AverageMs = InitialTargetMs;
		float DynamicMinMs = 0.0f;
	};

	/** What the model made of the recorded steps, and how the buffer times the game thread read compare with it. */
	struct FBufferRun
	{
		int32 NumSteps = 0;
		int32 NumStepsInRegime[static_cast<int32>(EBufferRegime::Num)] = {};
		int32 FirstOutputStep = INDEX_NONE;
		float FirstOutputMs = 0.0f;
		EBufferRegime FirstOutputRegime = EBufferRegime::NoOutput;
		int32 NumClampedToMin = 0;
		int32 NumClampedToMax = 0;
		int32 NumClampedToMaxFromMin = 0;
		int32 NumClampedToMaxSetting = 0;
		int32 NumStepsInLongDispatch = 0;
		float MinTargetMs = TNumericLimits<float>::Max();
		float MaxTargetMs = 0.0f;
		/** Fixture ticks from a step to the tick whose game thread read shows the step's target; the one value that fits best. */
		int32 LatencyTicks = INDEX_NONE;
		int32 NumTicksCompared = 0;
		int32 NumMismatches = MAX_int32;
		double MaxErrorMs = 0.0;
		int32 FirstMismatchTick = INDEX_NONE;
		float FirstMismatchObservedMs = 0.0f;
		float FirstMismatchExpectedMs = 0.0f;
		EBufferRegime FirstMismatchRegime = EBufferRegime::NoOutput;

		int32 NumIn(EBufferRegime Regime) const
		{
			return NumStepsInRegime[static_cast<int32>(Regime)];
		}
	};

	static FBufferRun EvaluateRun(const FStepLog& Log, const TArray<FBufferEpoch>& Epochs, const TArray<FBufferTick>& Ticks, float InitialControllerMs)
	{
		FBufferRun Run;
		Run.NumSteps = Log.Num();
		FBufferModel Model;
		TArray<float> OutputAfterStep;
		TArray<EBufferRegime> RegimeOfStep;
		OutputAfterStep.Reserve(Run.NumSteps);
		RegimeOfStep.Reserve(Run.NumSteps);
		int32 EpochIndex = 0;
		float LastOutputMs = InitialControllerMs;
		EBufferRegime PreviousRegime = EBufferRegime::Num;
		for (int32 StepIndex = 0; StepIndex < Run.NumSteps; ++StepIndex)
		{
			while (Epochs.IsValidIndex(EpochIndex + 1) && Epochs[EpochIndex + 1].FromStep <= StepIndex)
			{
				++EpochIndex;
			}
			const FServerStep Read = Log.Get(StepIndex);
			const FBufferStepResult Result = Model.Step(Read, Epochs.IsValidIndex(EpochIndex) ? Epochs[EpochIndex].Config : FBufferConfig());
			if (Result.Regime != EBufferRegime::NoOutput)
			{
				LastOutputMs = Result.TargetMs;
				if (Run.FirstOutputStep == INDEX_NONE)
				{
					Run.FirstOutputStep = StepIndex;
					Run.FirstOutputMs = Result.TargetMs;
					Run.FirstOutputRegime = Result.Regime;
				}
				Run.MinTargetMs = FMath::Min(Run.MinTargetMs, Result.TargetMs);
				Run.MaxTargetMs = FMath::Max(Run.MaxTargetMs, Result.TargetMs);
			}
			OutputAfterStep.Add(LastOutputMs);
			RegimeOfStep.Add(Result.Regime);
			++Run.NumStepsInRegime[static_cast<int32>(Result.Regime)];
			Run.NumClampedToMin += Result.bClampedToMin ? 1 : 0;
			Run.NumClampedToMax += Result.bClampedToMax ? 1 : 0;
			Run.NumClampedToMaxFromMin += (Result.bClampedToMax && Result.bMaxFromMin) ? 1 : 0;
			Run.NumClampedToMaxSetting += (Result.bClampedToMax && !Result.bMaxFromMin) ? 1 : 0;
			Run.NumStepsInLongDispatch += Read.IntervalNumSteps > 1 ? 1 : 0;
			if (Result.Regime != PreviousRegime || Result.bClampedToMin || Result.bClampedToMax || Read.IntervalNumSteps > 1)
			{
				UE_LOGF(LogNetPhysicsTests, Log, "InputBufferModel Step=%d Frame=%d Size=%d Interval=%d/%d Regime=%ls Target=%.5f Average=%.5f DynamicMin=%.5f ClampMin=%d ClampMax=%d",
					StepIndex, Read.Frame, Result.BufferSize, Read.IntervalStep, Read.IntervalNumSteps, GetRegimeName(Result.Regime), Result.TargetMs, Result.AverageMs, Result.DynamicMinMs, Result.bClampedToMin ? 1 : 0, Result.bClampedToMax ? 1 : 0);
			}
			PreviousRegime = Result.Regime;
		}

		for (int32 Latency = 0; Latency <= MaxLatencyTicks; ++Latency)
		{
			int32 NumMismatches = 0;
			double MaxErrorMs = 0.0;
			int32 FirstMismatchTick = INDEX_NONE;
			float FirstMismatchExpectedMs = 0.0f;
			EBufferRegime FirstMismatchRegime = EBufferRegime::NoOutput;
			for (int32 TickIndex = 0; TickIndex < Ticks.Num(); ++TickIndex)
			{
				/** The newest step whose output the game thread has taken by this tick; before the first output the controller holds what it had. */
				const int32 StepIndex = TickIndex >= Latency ? Ticks[TickIndex - Latency].NumSteps - 1 : INDEX_NONE;
				const float ExpectedMs = OutputAfterStep.IsValidIndex(StepIndex) ? OutputAfterStep[StepIndex] : InitialControllerMs;
				const double ErrorMs = FMath::Abs(static_cast<double>(Ticks[TickIndex].ObservedTargetMs) - static_cast<double>(ExpectedMs));
				MaxErrorMs = FMath::Max(MaxErrorMs, ErrorMs);
				if (ErrorMs > ToleranceMs)
				{
					++NumMismatches;
					if (FirstMismatchTick == INDEX_NONE)
					{
						FirstMismatchTick = TickIndex;
						FirstMismatchExpectedMs = ExpectedMs;
						FirstMismatchRegime = RegimeOfStep.IsValidIndex(StepIndex) ? RegimeOfStep[StepIndex] : EBufferRegime::NoOutput;
					}
				}
			}
			if (NumMismatches < Run.NumMismatches)
			{
				Run.LatencyTicks = Latency;
				Run.NumTicksCompared = Ticks.Num();
				Run.NumMismatches = NumMismatches;
				Run.MaxErrorMs = MaxErrorMs;
				Run.FirstMismatchTick = FirstMismatchTick;
				Run.FirstMismatchObservedMs = Ticks.IsValidIndex(FirstMismatchTick) ? Ticks[FirstMismatchTick].ObservedTargetMs : 0.0f;
				Run.FirstMismatchExpectedMs = FirstMismatchExpectedMs;
				Run.FirstMismatchRegime = FirstMismatchRegime;
			}
		}

		float PreviousObservedMs = -1.0f;
		int32 NumObservedLogged = 0;
		for (int32 TickIndex = 0; TickIndex < Ticks.Num() && NumObservedLogged < 400; ++TickIndex)
		{
			if (Ticks[TickIndex].ObservedTargetMs != PreviousObservedMs)
			{
				const int32 StepIndex = TickIndex >= Run.LatencyTicks ? Ticks[TickIndex - Run.LatencyTicks].NumSteps - 1 : INDEX_NONE;
				UE_LOGF(LogNetPhysicsTests, Log, "InputBufferObserved Tick=%d Steps=%d Target=%.5f Expected=%.5f", TickIndex, Ticks[TickIndex].NumSteps, Ticks[TickIndex].ObservedTargetMs, OutputAfterStep.IsValidIndex(StepIndex) ? OutputAfterStep[StepIndex] : InitialControllerMs);
				++NumObservedLogged;
			}
			PreviousObservedMs = Ticks[TickIndex].ObservedTargetMs;
		}
		return Run;
	}

	/** The pawn, the probe and what the case recorded. */
	struct FBufferScenario
	{
		FNetPhysBodyId Pawn;
		Chaos::FPhysicsSolver* ServerSolver = nullptr;
		FBufferProbe* Probe = nullptr;
		TSharedPtr<FStepLog, ESPMode::ThreadSafe> Log;
		TArray<FBufferEpoch> Epochs;
		TArray<FBufferTick> Ticks;
		float InitialControllerMs = 0.0f;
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
}

/** Unit.Math, input buffer target: the buffer time the server's component writes to the owner's player controller, against the scaling formula. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathInputBufferSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up on the Actor host with Config in force before the pawn spawns, and ticks until the owner drives the pawn. */
	bool SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferConfig& Config);
	void ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario);
	/** Sets the row's console variables; they are in force from the server's next step. */
	void SetConfig(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferConfig& Config);
	/** Ticks one frame at a time and reads the buffer time of the owner's controller on the server after each. */
	void TickAndObserve(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames);
	bool TickAndObserveUntil(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, TFunctionRef<bool()> Predicate, int32 MaxFrames);
	/** Loses everything the owner sends for NumFrames ticks. */
	void DropOwnerPackets(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames);
	/** NumFrames server ticks of three steps each. */
	void HitchServer(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathInputBufferSpec)

void FNetPhysUnitMathInputBufferSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-03 Input buffer target.ByBehaviour"), [this]()
	{
		FBufferScenario Scenario;
		ON_SCOPE_EXIT
		{
			ShutDownScenario(Scenario);
		};
		FBufferConfig Config;
		if (!SetUpScenario(Scenario, Config))
		{
			return;
		}

		/** The defaults: a buffer of one step is low, of two steps good. */
		TickAndObserve(Scenario, 90);

		/** Lost input packets empty the buffer: the target is bumped once per step. */
		DropOwnerPackets(Scenario, 6);
		TickAndObserve(Scenario, 60);

		/** A short running average and fast scale-down multipliers, so that a buffer above the target shows within seconds. */
		Config.AverageSeconds = 0.2f;
		Config.ScaleDownMinMultiplier = 1.0f;
		Config.ScaleDownMaxMultiplier = 3.0f;
		SetConfig(Scenario, Config);
		TickAndObserve(Scenario, 240);

		/** A minimum above the target lifts the target at once. */
		Config.MinBufferMs = 80.0f;
		SetConfig(Scenario, Config);
		TickAndObserve(Scenario, 10);
		Config.MinBufferMs = 17.0f;
		/** A maximum below the minimum plus two steps: the limit is the minimum plus two steps. */
		Config.MaxBufferMs = 50.0f;
		SetConfig(Scenario, Config);
		DropOwnerPackets(Scenario, 20);
		TickAndObserve(Scenario, 60);
		/** A maximum above it: the limit is the setting. */
		Config.MaxBufferMs = 120.0f;
		SetConfig(Scenario, Config);
		DropOwnerPackets(Scenario, 20);
		TickAndObserve(Scenario, 60);
		Config.MaxBufferMs = 90.0f;
		SetConfig(Scenario, Config);
		TickAndObserve(Scenario, 120);

		/** Server ticks of three steps: an empty buffer is bumped on the last step of a dispatch only, then on every step with the setting off. */
		HitchServer(Scenario, 2);
		TickAndObserve(Scenario, 60);
		Config.bBumpOncePerDispatch = false;
		SetConfig(Scenario, Config);
		HitchServer(Scenario, 2);
		TickAndObserve(Scenario, 60);

		Config.bEnabled = false;
		SetConfig(Scenario, Config);
		TickAndObserve(Scenario, 10);
		Config.bEnabled = true;
		SetConfig(Scenario, Config);
		TickAndObserve(Scenario, 30);

		const FBufferRun Run = EvaluateRun(*Scenario.Log, Scenario.Epochs, Scenario.Ticks, Scenario.InitialControllerMs);
		LogValue(TEXT("Steps"), Run.NumSteps);
		LogValue(TEXT("Ticks"), Scenario.Ticks.Num());
		LogValue(TEXT("LatencyTicks"), Run.LatencyTicks);
		LogValue(TEXT("InitialControllerMs"), Scenario.InitialControllerMs);
		LogValue(TEXT("FirstOutputMs"), Run.FirstOutputMs);
		LogValue(TEXT("StepsNotSetUp"), Run.NumIn(EBufferRegime::NotSetUp));
		LogValue(TEXT("StepsEmptyBump"), Run.NumIn(EBufferRegime::EmptyBump));
		LogValue(TEXT("StepsEmptyNoOp"), Run.NumIn(EBufferRegime::EmptyNoOp));
		LogValue(TEXT("StepsLow"), Run.NumIn(EBufferRegime::Low));
		LogValue(TEXT("StepsTooLarge"), Run.NumIn(EBufferRegime::TooLarge));
		LogValue(TEXT("StepsGood"), Run.NumIn(EBufferRegime::Good));
		LogValue(TEXT("StepsNoOutput"), Run.NumIn(EBufferRegime::NoOutput));
		LogValue(TEXT("ClampedToMin"), Run.NumClampedToMin);
		LogValue(TEXT("ClampedToMax"), Run.NumClampedToMax);
		LogValue(TEXT("ClampedToMaxFromMin"), Run.NumClampedToMaxFromMin);
		LogValue(TEXT("ClampedToMaxSetting"), Run.NumClampedToMaxSetting);
		LogValue(TEXT("MinTargetMs"), Run.MinTargetMs);
		LogValue(TEXT("MaxTargetMs"), Run.MaxTargetMs);
		LogValue(TEXT("MaxErrorMs"), Run.MaxErrorMs);
		LogValue(TEXT("Mismatches"), Run.NumMismatches);

		/** The first step either leaves the initial target alone or, with the buffer empty, bumps it once. */
		const float FirstBumpMs = Run.FirstOutputRegime == EBufferRegime::EmptyBump ? (Fixture.GetStepSeconds() * 1000.0f) * Config.BumpUpMultiplier : 0.0f;
		const bool bFirstRegimeKnown = Run.FirstOutputRegime == EBufferRegime::EmptyBump || Run.FirstOutputRegime == EBufferRegime::NotSetUp;
		Check(TEXT("U-MAT-03.4"), Run.FirstOutputStep != INDEX_NONE && bFirstRegimeKnown && FMath::IsNearlyEqual(static_cast<double>(Run.FirstOutputMs), static_cast<double>(InitialTargetMs + FirstBumpMs), ToleranceMs)
				&& Scenario.Ticks.Num() > 0 && FMath::IsNearlyEqual(static_cast<double>(Scenario.Ticks[0].ObservedTargetMs), static_cast<double>(InitialTargetMs + FirstBumpMs), ToleranceMs),
			FString::Printf(TEXT("the first step of the server's component is in the %s regime and the controller reads %g ms after it, expected the initial %g ms plus a bump of %g ms; before it the controller held %g ms"),
				GetRegimeName(Run.FirstOutputRegime), Scenario.Ticks.Num() > 0 ? Scenario.Ticks[0].ObservedTargetMs : -1.0f, InitialTargetMs, FirstBumpMs, Scenario.InitialControllerMs));
		Check(TEXT("U-MAT-03.5"), Run.NumIn(EBufferRegime::EmptyBump) >= 3 && Run.NumIn(EBufferRegime::Low) >= 3 && Run.NumIn(EBufferRegime::TooLarge) >= 3 && Run.NumIn(EBufferRegime::Good) >= 3,
			FString::Printf(TEXT("the script has to visit the four regimes: %d steps with an empty buffer bumped, %d low, %d too large, %d good (3 or more each)"), Run.NumIn(EBufferRegime::EmptyBump), Run.NumIn(EBufferRegime::Low), Run.NumIn(EBufferRegime::TooLarge), Run.NumIn(EBufferRegime::Good)));
		Check(TEXT("U-MAT-03.6"), Run.NumClampedToMin >= 1 && Run.NumClampedToMaxSetting >= 1 && Run.NumClampedToMaxFromMin >= 1,
			FString::Printf(TEXT("the script has to reach every limit: %d steps clamped to the minimum, %d to the maximum setting, %d to the minimum plus two steps (1 or more each); the target ran from %g to %g ms"), Run.NumClampedToMin, Run.NumClampedToMaxSetting, Run.NumClampedToMaxFromMin, Run.MinTargetMs, Run.MaxTargetMs));
		Check(TEXT("U-MAT-03.7"), Run.NumStepsInLongDispatch >= 6 && Run.NumIn(EBufferRegime::EmptyNoOp) >= 1,
			FString::Printf(TEXT("the script has to run an empty buffer inside a dispatch of several steps: %d steps in such dispatches (6 or more), %d of them not bumped because they were not the last of their dispatch (1 or more)"), Run.NumStepsInLongDispatch, Run.NumIn(EBufferRegime::EmptyNoOp)));
		Check(TEXT("U-MAT-03.8"), Run.NumMismatches == 0 && Run.NumTicksCompared == Scenario.Ticks.Num() && Run.NumTicksCompared > 0,
			FString::Printf(TEXT("the buffer time of the owner's controller on the server differs from the formula by more than %g ms on %d of %d ticks (none expected; largest difference %g ms), first on tick %d where it is %g ms and the formula gives %g ms in the %s regime; read %d ticks after the step"),
				ToleranceMs, Run.NumMismatches, Run.NumTicksCompared, Run.MaxErrorMs, Run.FirstMismatchTick, Run.FirstMismatchObservedMs, Run.FirstMismatchExpectedMs, GetRegimeName(Run.FirstMismatchRegime), Run.LatencyTicks));
	});
}

bool FNetPhysUnitMathInputBufferSpec::SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferConfig& Config)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	/** The engine's network physics component is what the Actor host puts on its pawn, so the case names that host. */
	FNetPhysCaseContext Context;
	Context.Host = GetActorHostName();
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return false;
	}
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
	const APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
	if (!Check(TEXT("U-MAT-03.2"), Component != nullptr && Component->GetNetworkPhysicsComponent_Internal() != nullptr && Scenario.ServerSolver != nullptr && ServerController != nullptr,
		FString::Printf(TEXT("the server's pawn has a network physics component with a physics thread half (%d) and the owner has a player controller on the server (%d), expected both"), Component != nullptr ? 1 : 0, ServerController != nullptr ? 1 : 0)))
	{
		return false;
	}
	CA_ASSUME(Component != nullptr && Scenario.ServerSolver != nullptr && ServerController != nullptr);
	const FStepLogRef Log = MakeShared<FStepLog, ESPMode::ThreadSafe>();
	Scenario.Log = Log;
	Scenario.InitialControllerMs = ServerController->GetTickOffsetBufferTime();
	Scenario.Probe = Scenario.ServerSolver->CreateAndRegisterSimCallbackObject_External<FBufferProbe>(Log, Component);

	const FNetPhysBodyId Pawn = Scenario.Pawn;
	const bool bSynced = TickAndObserveUntil(Scenario, [this]()
	{
		bool bAllAssigned = Fixture.NumClients() > 0;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			bAllAssigned &= Fixture.IsTickOffsetAssigned(ClientIndex);
		}
		return bAllAssigned;
	}, 600);
	const bool bControlled = bSynced && TickAndObserveUntil(Scenario, [this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 240);
	if (!Check(TEXT("U-MAT-03.3"), bSynced && bControlled, FString::Printf(TEXT("every client has its tick offset (%d) and the owner controls the pawn locally (%d), expected both"), bSynced ? 1 : 0, bControlled ? 1 : 0)))
	{
		return false;
	}
	TickAndObserve(Scenario, 30);
	Host.SetPawnMoveInput(Scenario.Pawn, FVector2D(HeldMove, 0.0));
	return true;
}

void FNetPhysUnitMathInputBufferSpec::ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	Fixture.SetDropPackets(FNetPhysFixture::GetClientWorldIndex(OwnerClient), false);
	if (Scenario.ServerSolver != nullptr && Scenario.Probe != nullptr)
	{
		Scenario.ServerSolver->UnregisterAndFreeSimCallbackObject_External(Scenario.Probe);
	}
	Scenario.Probe = nullptr;
	/** The probe is freed on the physics thread's next step, while the component it reads still exists. */
	Fixture.TickFrames(2);
}

void FNetPhysUnitMathInputBufferSpec::SetConfig(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferConfig& Config)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	FScopedNetPhysicsSettings& Settings = Fixture.GetSettings();
	bool bSet = Settings.SetInt(TEXT("np2.Resim.DynamicInputBufferScaling.Enabled"), Config.bEnabled ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.MinBufferTime"), Config.MinBufferMs);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.MaxBufferTime"), Config.MaxBufferMs);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.AverageTime"), Config.AverageSeconds);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.BumpUpMultiplier"), Config.BumpUpMultiplier);
	bSet &= Settings.SetInt(TEXT("np2.Resim.DynamicInputBufferScaling.BumpOncePerDispatch"), Config.bBumpOncePerDispatch ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.ScaleUpMultiplier"), Config.ScaleUpMultiplier);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.ScaleDownMinMultiplier"), Config.ScaleDownMinMultiplier);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.DynamicInputBufferScaling.ScaleDownMaxMultiplier"), Config.ScaleDownMaxMultiplier);
	Check(TEXT("U-MAT-03.1"), bSet, FString::Printf(TEXT("the console variables of the row could not all be set: %s"), *FString::Join(Settings.GetErrors(), TEXT("; "))));

	FBufferEpoch Epoch;
	Epoch.FromStep = Scenario.Log.IsValid() ? Scenario.Log->Num() : 0;
	Epoch.Config = Config;
	Scenario.Epochs.Add(Epoch);
}

void FNetPhysUnitMathInputBufferSpec::TickAndObserve(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		const APlayerController* ServerController = Fixture.GetServerPlayerController(OwnerClient);
		FBufferTick Tick;
		Tick.NumSteps = Scenario.Log.IsValid() ? Scenario.Log->Num() : 0;
		Tick.ObservedTargetMs = ServerController ? ServerController->GetTickOffsetBufferTime() : -1.0f;
		Scenario.Ticks.Add(Tick);
	}
}

bool FNetPhysUnitMathInputBufferSpec::TickAndObserveUntil(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, TFunctionRef<bool()> Predicate, int32 MaxFrames)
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

void FNetPhysUnitMathInputBufferSpec::DropOwnerPackets(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathInputBuffer;

	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Fixture.SetDropPackets(OwnerWorld, true);
	TickAndObserve(Scenario, NumFrames);
	Fixture.SetDropPackets(OwnerWorld, false);
}

void FNetPhysUnitMathInputBufferSpec::HitchServer(UE::NetPhysics::Tests::Private::UnitMathInputBuffer::FBufferScenario& Scenario, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;

	const float StepSeconds = Fixture.GetStepSeconds();
	Fixture.SetFrameSeconds(FNetPhysFixture::ServerWorldIndex, StepSeconds * 3.0f);
	TickAndObserve(Scenario, NumFrames);
	Fixture.SetFrameSeconds(FNetPhysFixture::ServerWorldIndex, StepSeconds);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
