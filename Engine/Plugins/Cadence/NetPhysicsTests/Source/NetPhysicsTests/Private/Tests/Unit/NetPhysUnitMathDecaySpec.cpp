// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Curves/CurveFloat.h"
#include "Curves/RichCurve.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "RewindData.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathDecay
{
	static constexpr double Tolerance = 1.0e-4;
	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr float HeldMove = 1.0f;
	static constexpr int32 ResimDepth = 14;
	static constexpr int32 WindowFrames = 6;
	/** A resimulation is refused for some frames after the last one, so a window waits this long for the steps it needs. */
	static constexpr int32 MaxWindowFrames = 90;

	/** What the three readers returned at the start of one physics step, beside the public inputs of their formulas. */
	struct FStepRead
	{
		bool bIsResim = false;
		bool bHasRewindData = false;
		bool bHasInputHistory = false;
		int32 SolverFrame = INDEX_NONE;
		int32 RewindCurrentFrame = INDEX_NONE;
		int32 RewindLatestFrame = INDEX_NONE;
		int32 NewestInputFrame = INDEX_NONE;
		int32 LatestStateFrame = INDEX_NONE;
		double StepSeconds = 0.0;
		float InputDecay = 0.0f;
		float ForwardPredictionSeconds = 0.0f;
		float RuntimeDecay = 0.0f;
	};

	/** The reads of one probe, written by the physics thread during a step and read by the case between steps. */
	class FReadLog
	{
	public:
		void Add(const FStepRead& Read)
		{
			FScopeLock ScopeLock(&Lock);
			Reads.Add(Read);
		}

		int32 Num() const
		{
			FScopeLock ScopeLock(&Lock);
			return Reads.Num();
		}

		FStepRead Get(int32 Index) const
		{
			FScopeLock ScopeLock(&Lock);
			return Reads.IsValidIndex(Index) ? Reads[Index] : FStepRead();
		}

	private:
		mutable FCriticalSection Lock;
		TArray<FStepRead> Reads;
	};

	using FReadLogRef = TSharedRef<FReadLog, ESPMode::ThreadSafe>;

	/** Calls the three readers of one network physics component on every step of its solver, resimulated steps included. */
	class FDecayProbe : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::Presimulate>
	{
	public:
		FDecayProbe(const FReadLogRef& InLog, const FAsyncNetworkPhysicsComponent* InComponent, const TSharedPtr<Chaos::FBaseRewindHistory>& InInputHistory)
			: Log(InLog)
			, Component(InComponent)
			, InputHistory(InInputHistory)
		{
		}

		virtual FName GetFNameForStatId() const override
		{
			return FName(TEXT("NetPhysUnitMathDecayProbe"));
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
			Chaos::FPBDRigidsSolver* RigidsSolver = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver());
			const Chaos::FRewindData* RewindData = RigidsSolver->GetRewindData();

			FStepRead Read;
			Read.bIsResim = GetSolver()->IsResimming();
			Read.bHasRewindData = RewindData != nullptr;
			Read.bHasInputHistory = InputHistory.IsValid();
			Read.SolverFrame = RigidsSolver->GetCurrentFrame();
			Read.RewindCurrentFrame = RewindData ? RewindData->CurrentFrame() : INDEX_NONE;
			Read.RewindLatestFrame = RewindData ? RewindData->GetLatestFrame() : INDEX_NONE;
			Read.NewestInputFrame = InputHistory.IsValid() ? InputHistory->GetLatestFrame() : INDEX_NONE;
			Read.LatestStateFrame = Component->GetLatestReceivedStateFrame();
			Read.StepSeconds = RigidsSolver->GetAsyncDeltaTime();
			Read.InputDecay = Component->GetCurrentInputDecay();
			Read.ForwardPredictionSeconds = Component->GetForwardPredictionTime();
			Read.RuntimeDecay = Component->GetCurrentSimProxyInputDecayAtRuntime();
			Log->Add(Read);
		}

		FReadLogRef Log;
		const FAsyncNetworkPhysicsComponent* Component = nullptr;
		TSharedPtr<Chaos::FBaseRewindHistory> InputHistory;
	};

	/** The settings of the row as one window of a case sets them. */
	struct FDecayConfig
	{
		bool bOverSetTime = false;
		float SetTimeSeconds = 0.15f;
		bool bLagScaling = false;
		float ReferenceLagMs = 100.0f;
		bool bApplyRuntimeDecay = false;
		float RuntimeDecay = 0.4f;
		bool bRuntimeLagScaling = false;
		/** True when the pawn's settings come from a data asset, whose curve has the keys (0,0), (0.5,1), (1,1); without one the curve has no keys. */
		bool bHasCurve = false;
	};

	static bool IsPredicting(const FStepRead& Read)
	{
		return Read.bIsResim && Read.bHasRewindData && Read.bHasInputHistory && Read.RewindCurrentFrame > Read.NewestInputFrame;
	}

	static double GetExpectedAlpha(const FStepRead& Read, const FDecayConfig& Config)
	{
		const double NumPredicted = static_cast<double>(Read.RewindCurrentFrame - Read.NewestInputFrame);
		const double MaxPredicted = Config.bOverSetTime ? static_cast<double>(Config.SetTimeSeconds) / Read.StepSeconds : static_cast<double>(Read.RewindLatestFrame - 1 - Read.NewestInputFrame);
		return MaxPredicted > 0.0 ? FMath::Clamp(NumPredicted / MaxPredicted, 0.0, 1.0) : 0.0;
	}

	/** Linear between the keys (0,0), (0.5,1), (1,1); a curve without keys evaluates to 0. */
	static double GetExpectedCurveValue(double Alpha, bool bHasCurve)
	{
		return bHasCurve ? FMath::Min(2.0 * Alpha, 1.0) : 0.0;
	}

	static double GetExpectedForwardPredictionSeconds(const FStepRead& Read)
	{
		if (!Read.bHasRewindData || Read.LatestStateFrame == INDEX_NONE)
		{
			return 0.0;
		}
		return static_cast<double>(FMath::Max(Read.RewindLatestFrame - Read.LatestStateFrame, 0)) * Read.StepSeconds;
	}

	static double GetExpectedLagScaledDecay(double Decay, double ForwardPredictionSeconds, double ReferenceLagMs)
	{
		const double ReferenceLagSeconds = ReferenceLagMs * 0.001;
		if (ReferenceLagSeconds < UE_DOUBLE_SMALL_NUMBER)
		{
			return Decay;
		}
		if (ForwardPredictionSeconds < UE_DOUBLE_SMALL_NUMBER)
		{
			return 0.0;
		}
		if (ForwardPredictionSeconds <= ReferenceLagSeconds)
		{
			return Decay * ForwardPredictionSeconds / ReferenceLagSeconds;
		}
		return 1.0 - (ReferenceLagSeconds / ForwardPredictionSeconds) * (1.0 - Decay);
	}

	static double GetExpectedInputDecay(const FStepRead& Read, const FDecayConfig& Config)
	{
		if (!IsPredicting(Read))
		{
			return 0.0;
		}
		double Decay = GetExpectedCurveValue(GetExpectedAlpha(Read, Config), Config.bHasCurve);
		if (Config.bLagScaling)
		{
			Decay = GetExpectedLagScaledDecay(Decay, GetExpectedForwardPredictionSeconds(Read), Config.ReferenceLagMs);
		}
		return FMath::Clamp(Decay, 0.0, 1.0);
	}

	static double GetExpectedRuntimeDecay(const FStepRead& Read, const FDecayConfig& Config)
	{
		double Decay = Config.RuntimeDecay;
		if (Config.bRuntimeLagScaling)
		{
			Decay = GetExpectedLagScaledDecay(Decay, GetExpectedForwardPredictionSeconds(Read), Config.ReferenceLagMs);
		}
		return FMath::Clamp(Decay, 0.0, 1.0);
	}

	/** What the reads of one window say against the formulas. A step predicts when it is resimulated and past the newest input. */
	struct FDecayWindow
	{
		int32 NumSteps = 0;
		int32 NumStepsWithoutHistoryOrRewindData = 0;
		int32 NumResimSteps = 0;
		int32 NumPredictingSteps = 0;
		int32 NumResimStepsNotPastNewestInput = 0;
		int32 NumForwardStepsPastNewestInput = 0;
		/** Predicting steps whose alpha is above 0 and below 0.5, where the asset's curve is between its end values. */
		int32 NumRisingSteps = 0;
		int32 NumStepsAtFullAlpha = 0;
		int32 NumStepsWithoutStateFrame = 0;
		int32 NumStepsAboveReferenceLag = 0;
		double MaxDecayErrorWhilePredicting = 0.0;
		double MinDecayWhilePredicting = 1.0;
		double MaxDecayWhilePredicting = 0.0;
		double MaxDecayWhileNotPredicting = 0.0;
		/** Over the predicting steps: how far the expected decay is from the one the other alpha mode would give. */
		double MaxGapToOtherAlphaMode = 0.0;
		double MaxForwardPredictionError = 0.0;
		double MinForwardPredictionSeconds = TNumericLimits<double>::Max();
		double MaxForwardPredictionSeconds = 0.0;
		double MaxRuntimeDecayError = 0.0;
		double MinRuntimeDecay = TNumericLimits<double>::Max();
		double MaxRuntimeDecay = 0.0;
		int32 NumForwardInputsApplied = 0;
		double MinAppliedMove = TNumericLimits<double>::Max();
		double MaxAppliedMove = 0.0;
	};

	static FDecayWindow JudgeReads(const FReadLog& Log, int32 FromIndex, const FDecayConfig& Config)
	{
		FDecayConfig OtherAlphaMode = Config;
		OtherAlphaMode.bOverSetTime = !Config.bOverSetTime;

		FDecayWindow Window;
		const int32 NumReads = Log.Num();
		for (int32 Index = FromIndex; Index < NumReads; ++Index)
		{
			const FStepRead Read = Log.Get(Index);
			++Window.NumSteps;
			Window.NumStepsWithoutHistoryOrRewindData += (Read.bHasRewindData && Read.bHasInputHistory) ? 0 : 1;
			Window.NumResimSteps += Read.bIsResim ? 1 : 0;
			Window.NumStepsWithoutStateFrame += Read.LatestStateFrame == INDEX_NONE ? 1 : 0;

			const double ExpectedForwardPrediction = GetExpectedForwardPredictionSeconds(Read);
			Window.NumStepsAboveReferenceLag += ExpectedForwardPrediction > static_cast<double>(Config.ReferenceLagMs) * 0.001 ? 1 : 0;
			Window.MaxForwardPredictionError = FMath::Max(Window.MaxForwardPredictionError, FMath::Abs(static_cast<double>(Read.ForwardPredictionSeconds) - ExpectedForwardPrediction));
			Window.MinForwardPredictionSeconds = FMath::Min(Window.MinForwardPredictionSeconds, static_cast<double>(Read.ForwardPredictionSeconds));
			Window.MaxForwardPredictionSeconds = FMath::Max(Window.MaxForwardPredictionSeconds, static_cast<double>(Read.ForwardPredictionSeconds));

			Window.MaxRuntimeDecayError = FMath::Max(Window.MaxRuntimeDecayError, FMath::Abs(static_cast<double>(Read.RuntimeDecay) - GetExpectedRuntimeDecay(Read, Config)));
			Window.MinRuntimeDecay = FMath::Min(Window.MinRuntimeDecay, static_cast<double>(Read.RuntimeDecay));
			Window.MaxRuntimeDecay = FMath::Max(Window.MaxRuntimeDecay, static_cast<double>(Read.RuntimeDecay));

			if (!IsPredicting(Read))
			{
				Window.NumResimStepsNotPastNewestInput += Read.bIsResim ? 1 : 0;
				Window.NumForwardStepsPastNewestInput += (!Read.bIsResim && Read.RewindCurrentFrame > Read.NewestInputFrame) ? 1 : 0;
				Window.MaxDecayWhileNotPredicting = FMath::Max(Window.MaxDecayWhileNotPredicting, static_cast<double>(Read.InputDecay));
				continue;
			}
			const double Alpha = GetExpectedAlpha(Read, Config);
			const double ExpectedDecay = GetExpectedInputDecay(Read, Config);
			++Window.NumPredictingSteps;
			Window.NumRisingSteps += (Alpha > 0.0 && Alpha < 0.5) ? 1 : 0;
			Window.NumStepsAtFullAlpha += Alpha >= 1.0 ? 1 : 0;
			Window.MaxDecayErrorWhilePredicting = FMath::Max(Window.MaxDecayErrorWhilePredicting, FMath::Abs(static_cast<double>(Read.InputDecay) - ExpectedDecay));
			Window.MinDecayWhilePredicting = FMath::Min(Window.MinDecayWhilePredicting, static_cast<double>(Read.InputDecay));
			Window.MaxDecayWhilePredicting = FMath::Max(Window.MaxDecayWhilePredicting, static_cast<double>(Read.InputDecay));
			Window.MaxGapToOtherAlphaMode = FMath::Max(Window.MaxGapToOtherAlphaMode, FMath::Abs(ExpectedDecay - GetExpectedInputDecay(Read, OtherAlphaMode)));
		}
		return Window;
	}

	/** What a window needs before it ends: resimulated steps past the newest input, and of those, steps with an alpha below 0.5. */
	struct FDecayNeeds
	{
		int32 MinPredictingSteps = 0;
		int32 MinRisingSteps = 0;
	};

	static bool HasNeededSteps(const FReadLog& Log, int32 FromIndex, const FDecayConfig& Config, const FDecayNeeds& Needs)
	{
		int32 NumPredictingSteps = 0;
		int32 NumRisingSteps = 0;
		const int32 NumReads = Log.Num();
		for (int32 Index = FromIndex; Index < NumReads; ++Index)
		{
			const FStepRead Read = Log.Get(Index);
			if (IsPredicting(Read))
			{
				const double Alpha = GetExpectedAlpha(Read, Config);
				++NumPredictingSteps;
				NumRisingSteps += (Alpha > 0.0 && Alpha < 0.5) ? 1 : 0;
			}
		}
		return NumPredictingSteps >= Needs.MinPredictingSteps && NumRisingSteps >= Needs.MinRisingSteps;
	}

	/** Adds what the observer applied in forward steps, from the pawn's callback rows of index FromIndex on. */
	static void JudgeAppliedInputs(const TArray<FNetPhysPawnCallbackRow>& Rows, int32 FromIndex, FDecayWindow& Window)
	{
		for (int32 Index = FromIndex; Index < Rows.Num(); ++Index)
		{
			const FNetPhysPawnCallbackRow& Row = Rows[Index];
			if (Row.Kind != ENetPhysPawnCallback::ApplyInput || Row.bIsResim)
			{
				continue;
			}
			++Window.NumForwardInputsApplied;
			Window.MinAppliedMove = FMath::Min(Window.MinAppliedMove, static_cast<double>(Row.Value));
			Window.MaxAppliedMove = FMath::Max(Window.MaxAppliedMove, static_cast<double>(Row.Value));
		}
	}

	struct FDecayWindows
	{
		FDecayWindow Observer;
		FDecayWindow Server;
	};

	/** The pawn, the probes and the asset of one case. */
	struct FDecayScenario
	{
		FNetPhysBodyId Pawn;
		Chaos::FPhysicsSolver* ObserverSolver = nullptr;
		Chaos::FPhysicsSolver* ServerSolver = nullptr;
		FDecayProbe* ObserverProbe = nullptr;
		FDecayProbe* ServerProbe = nullptr;
		TSharedPtr<FReadLog, ESPMode::ThreadSafe> ObserverLog;
		TSharedPtr<FReadLog, ESPMode::ThreadSafe> ServerLog;
		TStrongObjectPtr<UObject> AssetKeeper;
		TArray<FDelegateHandle> SpawnHandles;
		/** The ids of the checks the two cases share, one set per case. */
		const TCHAR* SettingsCheckId = TEXT("U-MAT-01.1");
		const TCHAR* ProbeCheckId = TEXT("U-MAT-01.2");
		const TCHAR* PawnCheckId = TEXT("U-MAT-01.21");
	};

	/** The data asset class is not exported from its module, so it is found and made through reflection, as a script does. */
	static UNetworkPhysicsSettingsDataAsset* NewSettingsAsset()
	{
		UClass* AssetClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.NetworkPhysicsSettingsDataAsset"));
		return AssetClass ? static_cast<UNetworkPhysicsSettingsDataAsset*>(NewObject<UObject>(GetTransientPackage(), AssetClass)) : nullptr;
	}

	static FString DescribeAssetCurve(UNetworkPhysicsSettingsDataAsset* Asset)
	{
		const FStructProperty* SettingsProperty = Asset ? FindFProperty<FStructProperty>(Asset->GetClass(), TEXT("Settings")) : nullptr;
		const FNetworkPhysicsSettingsData* Data = SettingsProperty ? SettingsProperty->ContainerPtrToValuePtr<FNetworkPhysicsSettingsData>(Asset) : nullptr;
		if (Data == nullptr)
		{
			return TEXT("no settings");
		}
		const TArray<FRichCurveKey>& Keys = Data->NetworkPhysicsComponentSettings.InputDecayCurve.GetRichCurveConst()->GetConstRefOfKeys();
		FString Description;
		for (int32 KeyIndex = 0; KeyIndex < Keys.Num(); ++KeyIndex)
		{
			Description += FString::Printf(TEXT("(%g,%g,%s)"), Keys[KeyIndex].Time, Keys[KeyIndex].Value, Keys[KeyIndex].InterpMode == RCIM_Linear ? TEXT("linear") : TEXT("other"));
		}
		return Description;
	}

	/** The asset is a class default in production; the test pawn gets its settings component before its components register and initialize. */
	static void AddSettingsComponentBeforeInitialization(AActor* Actor, UNetworkPhysicsSettingsDataAsset* Asset)
	{
		if (Actor == nullptr || Asset == nullptr || !Actor->IsA<ANetPhysTestPawn>())
		{
			return;
		}
		UNetworkPhysicsSettingsComponent* SettingsComponent = NewObject<UNetworkPhysicsSettingsComponent>(Actor);
		SettingsComponent->SettingsDataAsset = Asset;
		Actor->AddInstanceComponent(SettingsComponent);
	}

	static ANetPhysTestPawn* FindPawn(UWorld* World)
	{
		if (World == nullptr)
		{
			return nullptr;
		}
		TActorIterator<ANetPhysTestPawn> It(World);
		return It ? *It : nullptr;
	}

	static Chaos::FPhysicsSolver* GetWorldSolver(UWorld* World)
	{
		FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
		return Scene ? Scene->GetSolver() : nullptr;
	}

	/** Registers a probe on the pawn's network physics component in World; null when the pawn has no physics thread half there. */
	static FDecayProbe* AddProbe(UWorld* World, const FReadLogRef& Log)
	{
		ANetPhysTestPawn* Pawn = FindPawn(World);
		UNetworkPhysicsComponent* Component = Pawn ? Pawn->FindComponentByClass<UNetworkPhysicsComponent>() : nullptr;
		Chaos::FPhysicsSolver* Solver = GetWorldSolver(World);
		const FAsyncNetworkPhysicsComponent* PhysicsThreadHalf = Component ? Component->GetNetworkPhysicsComponent_Internal() : nullptr;
		if (Solver == nullptr || PhysicsThreadHalf == nullptr)
		{
			return nullptr;
		}
		return Solver->CreateAndRegisterSimCallbackObject_External<FDecayProbe>(Log, PhysicsThreadHalf, Component->GetInputHistory_Internal());
	}
}

/** Unit.Math, input decay: what the three decay readers of a network physics component return on a simulated proxy, against their formulas. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathDecaySpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up on the Actor host with a pawn the owner drives and a probe on the observer's and the server's copy; with bWithAsset every copy gets a settings component on one new data asset. */
	bool SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario, bool bWithAsset);
	void ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario);
	/** Sets the row's console variables to Config, asks the observer to resimulate until the window holds NumRisingSteps steps with an alpha below 0.5 among three or more past the newest input (INDEX_NONE: no resimulation asked for), and judges every step read since. */
	UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayWindows RunWindow(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayConfig& Config, int32 NumRisingSteps);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathDecaySpec)

void FNetPhysUnitMathDecaySpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDecay;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-01 Input decay without a settings asset.ByBehaviour"), [this]()
	{
		FDecayScenario Scenario;
		ON_SCOPE_EXIT
		{
			ShutDownScenario(Scenario);
		};
		if (!SetUpScenario(Scenario, /*bWithAsset*/ false))
		{
			return;
		}

		FDecayConfig Config;
		const FDecayWindows Plain = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		LogValue(TEXT("ResimSteps"), Plain.Observer.NumResimSteps);
		LogValue(TEXT("PredictingSteps"), Plain.Observer.NumPredictingSteps);
		LogValue(TEXT("ForwardPredictionSeconds"), Plain.Observer.MaxForwardPredictionSeconds);
		LogValue(TEXT("ServerStepsWithoutStateFrame"), Plain.Server.NumStepsWithoutStateFrame);
		if (!Check(TEXT("U-MAT-01.3"), Plain.Observer.NumStepsWithoutHistoryOrRewindData == 0 && Plain.Observer.NumPredictingSteps >= 3 && Plain.Observer.NumStepsAtFullAlpha >= 1
				&& Plain.Observer.NumResimStepsNotPastNewestInput >= 1 && Plain.Observer.NumForwardStepsPastNewestInput >= 1,
			FString::Printf(TEXT("the window has to hold every kind of step: %d of %d steps without input history or rewind data (0 expected), %d resimulated steps past the newest input (3 or more), %d of them at alpha 1 (1 or more), %d resimulated steps not past it (1 or more), %d forward steps past it (1 or more)"),
				Plain.Observer.NumStepsWithoutHistoryOrRewindData, Plain.Observer.NumSteps, Plain.Observer.NumPredictingSteps, Plain.Observer.NumStepsAtFullAlpha, Plain.Observer.NumResimStepsNotPastNewestInput, Plain.Observer.NumForwardStepsPastNewestInput)))
		{
			return;
		}
		Check(TEXT("U-MAT-01.4"), Plain.Observer.MaxDecayWhileNotPredicting == 0.0 && Plain.Server.MaxDecayWhileNotPredicting == 0.0 && Plain.Server.NumPredictingSteps == 0,
			FString::Printf(TEXT("outside a resimulation and on resimulated steps not past the newest input the decay is at most %g on the observer and %g on the server, expected 0"), Plain.Observer.MaxDecayWhileNotPredicting, Plain.Server.MaxDecayWhileNotPredicting));
		/** Char.: without a data asset the curve has no keys, so the decay is 0 at every alpha (DEF-19). */
		Check(TEXT("U-MAT-01.5"), Plain.Observer.MaxDecayWhilePredicting == 0.0,
			FString::Printf(TEXT("without a data asset the decay over %d resimulated steps past the newest input, alpha up to 1, is at most %g; pinned: 0, the curve has no keys"), Plain.Observer.NumPredictingSteps, Plain.Observer.MaxDecayWhilePredicting));
		Check(TEXT("U-MAT-01.6"), Plain.Observer.MaxForwardPredictionError <= Tolerance && Plain.Observer.MinForwardPredictionSeconds > 0.0,
			FString::Printf(TEXT("forward prediction time on the observer is %g to %g s and at most %g from (rewind latest frame - latest received state frame) * step, expected above 0 and equal"), Plain.Observer.MinForwardPredictionSeconds, Plain.Observer.MaxForwardPredictionSeconds, Plain.Observer.MaxForwardPredictionError));
		Check(TEXT("U-MAT-01.7"), Plain.Server.NumSteps > 0 && Plain.Server.NumStepsWithoutStateFrame == Plain.Server.NumSteps && Plain.Server.MaxForwardPredictionSeconds == 0.0,
			FString::Printf(TEXT("the server's copy received no state frame on %d of %d steps and reads a forward prediction time of at most %g s, expected none received and 0"), Plain.Server.NumStepsWithoutStateFrame, Plain.Server.NumSteps, Plain.Server.MaxForwardPredictionSeconds));
		Check(TEXT("U-MAT-01.8"), Plain.Observer.MaxRuntimeDecayError <= Tolerance && Plain.Server.MaxRuntimeDecayError <= Tolerance,
			FString::Printf(TEXT("the runtime decay reads %g to %g on the observer and %g to %g on the server, expected the set %g without lag scaling"), Plain.Observer.MinRuntimeDecay, Plain.Observer.MaxRuntimeDecay, Plain.Server.MinRuntimeDecay, Plain.Server.MaxRuntimeDecay, Config.RuntimeDecay));
		Check(TEXT("U-MAT-01.9"), Plain.Observer.NumForwardInputsApplied > 0 && FMath::IsNearlyEqual(Plain.Observer.MinAppliedMove, static_cast<double>(HeldMove), Tolerance) && FMath::IsNearlyEqual(Plain.Observer.MaxAppliedMove, static_cast<double>(HeldMove), Tolerance),
			FString::Printf(TEXT("with the runtime decay not applied the observer applied %d forward inputs of %g to %g, expected the held %g"), Plain.Observer.NumForwardInputsApplied, Plain.Observer.MinAppliedMove, Plain.Observer.MaxAppliedMove, HeldMove));

		Config.bOverSetTime = true;
		Config.SetTimeSeconds = 0.5f;
		const FDecayWindows OverSetTime = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		/** Char.: the keyless curve also gives 0 when alpha runs over a set time. */
		Check(TEXT("U-MAT-01.10"), OverSetTime.Observer.NumPredictingSteps >= 3 && OverSetTime.Observer.MaxDecayWhilePredicting == 0.0 && OverSetTime.Observer.MaxDecayWhileNotPredicting == 0.0,
			FString::Printf(TEXT("without a data asset and alpha over a set time the decay over %d resimulated steps past the newest input is at most %g; pinned: 0"), OverSetTime.Observer.NumPredictingSteps, OverSetTime.Observer.MaxDecayWhilePredicting));
		Config.bOverSetTime = false;

		/** A reference below the measured lag: the keyless curve's 0 becomes 1 - reference / lag. */
		Config.bLagScaling = true;
		Config.bRuntimeLagScaling = true;
		Config.ReferenceLagMs = 100.0f;
		const FDecayWindows AboveReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		LogValue(TEXT("DecayAboveReferenceLag"), AboveReference.Observer.MaxDecayWhilePredicting);
		Check(TEXT("U-MAT-01.11"), AboveReference.Observer.NumPredictingSteps >= 3 && AboveReference.Observer.NumStepsAboveReferenceLag == AboveReference.Observer.NumSteps,
			FString::Printf(TEXT("the window has to be above the reference lag: %d resimulated steps past the newest input (3 or more), %d of %d steps with a forward prediction time above %g ms (all), which is %g to %g s"),
				AboveReference.Observer.NumPredictingSteps, AboveReference.Observer.NumStepsAboveReferenceLag, AboveReference.Observer.NumSteps, Config.ReferenceLagMs, AboveReference.Observer.MinForwardPredictionSeconds, AboveReference.Observer.MaxForwardPredictionSeconds));
		Check(TEXT("U-MAT-01.12"), AboveReference.Observer.MaxDecayErrorWhilePredicting <= Tolerance && AboveReference.Observer.MinDecayWhilePredicting > 0.0 && AboveReference.Observer.MaxDecayWhileNotPredicting == 0.0,
			FString::Printf(TEXT("lag scaling above the reference: the decay past the newest input is %g to %g and at most %g from 1 - (reference / lag) * (1 - curve), expected above 0 and equal; elsewhere at most %g, expected 0"),
				AboveReference.Observer.MinDecayWhilePredicting, AboveReference.Observer.MaxDecayWhilePredicting, AboveReference.Observer.MaxDecayErrorWhilePredicting, AboveReference.Observer.MaxDecayWhileNotPredicting));
		Check(TEXT("U-MAT-01.13"), AboveReference.Observer.MaxRuntimeDecayError <= Tolerance && AboveReference.Observer.MinRuntimeDecay > static_cast<double>(Config.RuntimeDecay),
			FString::Printf(TEXT("runtime decay with lag scaling above the reference reads %g to %g on the observer, at most %g from 1 - (reference / lag) * (1 - %g), expected above %g and equal"),
				AboveReference.Observer.MinRuntimeDecay, AboveReference.Observer.MaxRuntimeDecay, AboveReference.Observer.MaxRuntimeDecayError, Config.RuntimeDecay, Config.RuntimeDecay));
		Check(TEXT("U-MAT-01.14"), AboveReference.Server.NumSteps > 0 && AboveReference.Server.NumStepsWithoutStateFrame == AboveReference.Server.NumSteps && AboveReference.Server.MaxRuntimeDecay == 0.0,
			FString::Printf(TEXT("runtime decay with lag scaling and no lag (the server's copy, %d of %d steps without a state frame) reads at most %g, expected 0"), AboveReference.Server.NumStepsWithoutStateFrame, AboveReference.Server.NumSteps, AboveReference.Server.MaxRuntimeDecay));

		Config.ReferenceLagMs = 1000.0f;
		const FDecayWindows BelowReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		LogValue(TEXT("RuntimeDecayBelowReferenceLag"), BelowReference.Observer.MaxRuntimeDecay);
		Check(TEXT("U-MAT-01.15"), BelowReference.Observer.NumPredictingSteps >= 3 && BelowReference.Observer.NumStepsAboveReferenceLag == 0,
			FString::Printf(TEXT("the window has to be at or below the reference lag: %d resimulated steps past the newest input (3 or more), %d of %d steps with a forward prediction time above %g ms (none), which is %g to %g s"),
				BelowReference.Observer.NumPredictingSteps, BelowReference.Observer.NumStepsAboveReferenceLag, BelowReference.Observer.NumSteps, Config.ReferenceLagMs, BelowReference.Observer.MinForwardPredictionSeconds, BelowReference.Observer.MaxForwardPredictionSeconds));
		Check(TEXT("U-MAT-01.16"), BelowReference.Observer.MaxDecayWhilePredicting == 0.0 && BelowReference.Observer.MaxDecayWhileNotPredicting == 0.0,
			FString::Printf(TEXT("lag scaling at or below the reference: the decay is at most %g past the newest input, expected the keyless curve's 0 * lag / reference = 0"), BelowReference.Observer.MaxDecayWhilePredicting));
		Check(TEXT("U-MAT-01.17"), BelowReference.Observer.MaxRuntimeDecayError <= Tolerance && BelowReference.Observer.MinRuntimeDecay > 0.0 && BelowReference.Observer.MaxRuntimeDecay < static_cast<double>(Config.RuntimeDecay),
			FString::Printf(TEXT("runtime decay with lag scaling at or below the reference reads %g to %g on the observer, at most %g from %g * lag / reference, expected between 0 and %g and equal"),
				BelowReference.Observer.MinRuntimeDecay, BelowReference.Observer.MaxRuntimeDecay, BelowReference.Observer.MaxRuntimeDecayError, Config.RuntimeDecay, Config.RuntimeDecay));

		Config.ReferenceLagMs = 0.0f;
		const FDecayWindows NoReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		Check(TEXT("U-MAT-01.18"), NoReference.Observer.NumPredictingSteps >= 3 && NoReference.Observer.MaxDecayWhilePredicting == 0.0 && NoReference.Observer.MaxRuntimeDecayError <= Tolerance
				&& FMath::IsNearlyEqual(NoReference.Observer.MinRuntimeDecay, static_cast<double>(Config.RuntimeDecay), Tolerance),
			FString::Printf(TEXT("lag scaling with a reference of 0 scales nothing: the decay over %d resimulated steps past the newest input is at most %g (0 expected) and the runtime decay reads %g to %g (%g expected)"),
				NoReference.Observer.NumPredictingSteps, NoReference.Observer.MaxDecayWhilePredicting, NoReference.Observer.MinRuntimeDecay, NoReference.Observer.MaxRuntimeDecay, Config.RuntimeDecay));
		Config.bLagScaling = false;
		Config.bRuntimeLagScaling = false;
		Config.ReferenceLagMs = 100.0f;

		Config.RuntimeDecay = 1.5f;
		const FDecayWindows AboveOne = RunWindow(Scenario, Config, /*NumRisingSteps*/ INDEX_NONE);
		Config.RuntimeDecay = -0.5f;
		const FDecayWindows BelowZero = RunWindow(Scenario, Config, /*NumRisingSteps*/ INDEX_NONE);
		Check(TEXT("U-MAT-01.19"), AboveOne.Observer.NumSteps > 0 && AboveOne.Observer.MinRuntimeDecay == 1.0 && AboveOne.Observer.MaxRuntimeDecay == 1.0 && BelowZero.Observer.NumSteps > 0 && BelowZero.Observer.MinRuntimeDecay == 0.0 && BelowZero.Observer.MaxRuntimeDecay == 0.0,
			FString::Printf(TEXT("the runtime decay is clamped to 0..1: set to 1.5 it reads %g to %g (1 expected), set to -0.5 it reads %g to %g (0 expected)"), AboveOne.Observer.MinRuntimeDecay, AboveOne.Observer.MaxRuntimeDecay, BelowZero.Observer.MinRuntimeDecay, BelowZero.Observer.MaxRuntimeDecay));

		Config.RuntimeDecay = 0.4f;
		Config.bApplyRuntimeDecay = true;
		const FDecayWindows Applied = RunWindow(Scenario, Config, /*NumRisingSteps*/ INDEX_NONE);
		const double ExpectedAppliedMove = static_cast<double>(HeldMove) * (1.0 - static_cast<double>(Config.RuntimeDecay));
		LogValue(TEXT("AppliedMoveWithRuntimeDecay"), Applied.Observer.MinAppliedMove);
		Check(TEXT("U-MAT-01.20"), Applied.Observer.NumForwardInputsApplied > 0 && FMath::IsNearlyEqual(Applied.Observer.MinAppliedMove, ExpectedAppliedMove, Tolerance) && FMath::IsNearlyEqual(Applied.Observer.MaxAppliedMove, ExpectedAppliedMove, Tolerance),
			FString::Printf(TEXT("with the runtime decay applied the observer applied %d forward inputs of %g to %g, expected the held %g * (1 - %g) = %g"), Applied.Observer.NumForwardInputsApplied, Applied.Observer.MinAppliedMove, Applied.Observer.MaxAppliedMove, HeldMove, Config.RuntimeDecay, ExpectedAppliedMove));
	});

	Case(TEXT("U-MAT-01 Input decay over the curve of a settings asset.ByBehaviour"), [this]()
	{
		FDecayScenario Scenario;
		ON_SCOPE_EXIT
		{
			ShutDownScenario(Scenario);
		};
		if (!SetUpScenario(Scenario, /*bWithAsset*/ true))
		{
			return;
		}

		FDecayConfig Config;
		Config.bHasCurve = true;
		const FDecayWindows OverSpan = RunWindow(Scenario, Config, /*NumRisingSteps*/ 1);
		LogValue(TEXT("ResimSteps"), OverSpan.Observer.NumResimSteps);
		LogValue(TEXT("PredictingSteps"), OverSpan.Observer.NumPredictingSteps);
		LogValue(TEXT("RisingSteps"), OverSpan.Observer.NumRisingSteps);
		LogValue(TEXT("MinDecayOverSpan"), OverSpan.Observer.MinDecayWhilePredicting);
		if (!Check(TEXT("U-MAT-01.32"), OverSpan.Observer.NumStepsWithoutHistoryOrRewindData == 0 && OverSpan.Observer.NumPredictingSteps >= 3 && OverSpan.Observer.NumRisingSteps >= 1 && OverSpan.Observer.NumStepsAtFullAlpha >= 1
				&& OverSpan.Observer.NumResimStepsNotPastNewestInput >= 1 && OverSpan.Observer.NumForwardStepsPastNewestInput >= 1,
			FString::Printf(TEXT("the window has to hold every kind of step: %d of %d steps without input history or rewind data (0 expected), %d resimulated steps past the newest input (3 or more), %d of them with alpha below 0.5 and %d at alpha 1 (1 or more each), %d resimulated steps not past it (1 or more), %d forward steps past it (1 or more)"),
				OverSpan.Observer.NumStepsWithoutHistoryOrRewindData, OverSpan.Observer.NumSteps, OverSpan.Observer.NumPredictingSteps, OverSpan.Observer.NumRisingSteps, OverSpan.Observer.NumStepsAtFullAlpha, OverSpan.Observer.NumResimStepsNotPastNewestInput, OverSpan.Observer.NumForwardStepsPastNewestInput)))
		{
			return;
		}
		Check(TEXT("U-MAT-01.33"), OverSpan.Observer.MaxDecayErrorWhilePredicting <= Tolerance && OverSpan.Observer.MinDecayWhilePredicting > 0.0 && OverSpan.Observer.MinDecayWhilePredicting < 1.0 && OverSpan.Observer.MaxDecayWhilePredicting == 1.0,
			FString::Printf(TEXT("alpha over the resimulation span: the decay past the newest input is %g to %g and at most %g from the curve at (frame - newest input) / (rewind latest frame - 1 - newest input), expected to rise from between 0 and 1 to 1 and equal"),
				OverSpan.Observer.MinDecayWhilePredicting, OverSpan.Observer.MaxDecayWhilePredicting, OverSpan.Observer.MaxDecayErrorWhilePredicting));
		Check(TEXT("U-MAT-01.34"), OverSpan.Observer.MaxDecayWhileNotPredicting == 0.0,
			FString::Printf(TEXT("outside a resimulation and on resimulated steps not past the newest input the decay is at most %g, expected 0"), OverSpan.Observer.MaxDecayWhileNotPredicting));

		Config.bOverSetTime = true;
		Config.SetTimeSeconds = 0.5f;
		const FDecayWindows OverLongTime = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		LogValue(TEXT("MaxDecayOverLongSetTime"), OverLongTime.Observer.MaxDecayWhilePredicting);
		Check(TEXT("U-MAT-01.35"), OverLongTime.Observer.NumPredictingSteps >= 3 && OverLongTime.Observer.MaxGapToOtherAlphaMode > 0.05 && OverLongTime.Observer.MaxDecayErrorWhilePredicting <= Tolerance && OverLongTime.Observer.MaxDecayWhileNotPredicting == 0.0,
			FString::Printf(TEXT("alpha over a set time of %g s: the decay over %d resimulated steps past the newest input is %g to %g and at most %g from the curve at (frame - newest input) / (set time / step), expected equal; the span formula differs by up to %g, which has to be above 0.05 to tell the two apart"),
				Config.SetTimeSeconds, OverLongTime.Observer.NumPredictingSteps, OverLongTime.Observer.MinDecayWhilePredicting, OverLongTime.Observer.MaxDecayWhilePredicting, OverLongTime.Observer.MaxDecayErrorWhilePredicting, OverLongTime.Observer.MaxGapToOtherAlphaMode));

		Config.SetTimeSeconds = 0.05f;
		const FDecayWindows OverShortTime = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		Check(TEXT("U-MAT-01.36"), OverShortTime.Observer.NumPredictingSteps >= 3 && OverShortTime.Observer.NumStepsAtFullAlpha >= 2 && OverShortTime.Observer.MaxDecayErrorWhilePredicting <= Tolerance && OverShortTime.Observer.MinDecayWhilePredicting == 1.0,
			FString::Printf(TEXT("alpha over a set time of %g s, shorter than two steps: the decay over %d resimulated steps past the newest input (%d with alpha clamped to 1) is %g to %g, expected 1 on all"),
				Config.SetTimeSeconds, OverShortTime.Observer.NumPredictingSteps, OverShortTime.Observer.NumStepsAtFullAlpha, OverShortTime.Observer.MinDecayWhilePredicting, OverShortTime.Observer.MaxDecayWhilePredicting));

		Config.SetTimeSeconds = 0.0f;
		const FDecayWindows OverNoTime = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		Check(TEXT("U-MAT-01.37"), OverNoTime.Observer.NumPredictingSteps >= 3 && OverNoTime.Observer.MaxDecayWhilePredicting == 0.0,
			FString::Printf(TEXT("alpha over a set time of 0: the decay over %d resimulated steps past the newest input is at most %g, expected 0 because nothing is predicted over"), OverNoTime.Observer.NumPredictingSteps, OverNoTime.Observer.MaxDecayWhilePredicting));
		Config.bOverSetTime = false;
		Config.SetTimeSeconds = 0.15f;

		Config.bLagScaling = true;
		Config.ReferenceLagMs = 1000.0f;
		const FDecayWindows BelowReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 0);
		LogValue(TEXT("MaxDecayBelowReferenceLag"), BelowReference.Observer.MaxDecayWhilePredicting);
		Check(TEXT("U-MAT-01.38"), BelowReference.Observer.NumPredictingSteps >= 3 && BelowReference.Observer.NumStepsAboveReferenceLag == 0 && BelowReference.Observer.MaxDecayErrorWhilePredicting <= Tolerance
				&& BelowReference.Observer.MaxDecayWhilePredicting > 0.0 && BelowReference.Observer.MaxDecayWhilePredicting < 1.0,
			FString::Printf(TEXT("lag scaling at or below the reference of %g ms (%d of %d steps above it, none expected; lag %g to %g s): the decay over %d resimulated steps past the newest input is %g to %g and at most %g from curve * lag / reference, expected below 1 and equal"),
				Config.ReferenceLagMs, BelowReference.Observer.NumStepsAboveReferenceLag, BelowReference.Observer.NumSteps, BelowReference.Observer.MinForwardPredictionSeconds, BelowReference.Observer.MaxForwardPredictionSeconds,
				BelowReference.Observer.NumPredictingSteps, BelowReference.Observer.MinDecayWhilePredicting, BelowReference.Observer.MaxDecayWhilePredicting, BelowReference.Observer.MaxDecayErrorWhilePredicting));

		Config.ReferenceLagMs = 100.0f;
		const FDecayWindows AboveReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 1);
		LogValue(TEXT("MinDecayAboveReferenceLag"), AboveReference.Observer.MinDecayWhilePredicting);
		Check(TEXT("U-MAT-01.39"), AboveReference.Observer.NumPredictingSteps >= 3 && AboveReference.Observer.NumRisingSteps >= 1 && AboveReference.Observer.NumStepsAboveReferenceLag == AboveReference.Observer.NumSteps
				&& AboveReference.Observer.MaxDecayErrorWhilePredicting <= Tolerance && AboveReference.Observer.MinDecayWhilePredicting > 0.0 && AboveReference.Observer.MinDecayWhilePredicting < 1.0,
			FString::Printf(TEXT("lag scaling above the reference of %g ms (%d of %d steps above it, all expected; lag %g to %g s): the decay over %d resimulated steps past the newest input is %g to %g and at most %g from 1 - (reference / lag) * (1 - curve), expected equal"),
				Config.ReferenceLagMs, AboveReference.Observer.NumStepsAboveReferenceLag, AboveReference.Observer.NumSteps, AboveReference.Observer.MinForwardPredictionSeconds, AboveReference.Observer.MaxForwardPredictionSeconds,
				AboveReference.Observer.NumPredictingSteps, AboveReference.Observer.MinDecayWhilePredicting, AboveReference.Observer.MaxDecayWhilePredicting, AboveReference.Observer.MaxDecayErrorWhilePredicting));

		Config.ReferenceLagMs = 0.0f;
		const FDecayWindows NoReference = RunWindow(Scenario, Config, /*NumRisingSteps*/ 1);
		Check(TEXT("U-MAT-01.40"), NoReference.Observer.NumPredictingSteps >= 3 && NoReference.Observer.NumRisingSteps >= 1 && NoReference.Observer.MaxDecayErrorWhilePredicting <= Tolerance && NoReference.Observer.MaxDecayWhilePredicting == 1.0,
			FString::Printf(TEXT("lag scaling with a reference of 0 scales nothing: the decay over %d resimulated steps past the newest input is %g to %g and at most %g from the curve alone, expected equal"),
				NoReference.Observer.NumPredictingSteps, NoReference.Observer.MinDecayWhilePredicting, NoReference.Observer.MaxDecayWhilePredicting, NoReference.Observer.MaxDecayErrorWhilePredicting));
	});
}

bool FNetPhysUnitMathDecaySpec::SetUpScenario(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario, bool bWithAsset)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDecay;

	/** The engine's network physics component is what the Actor host puts on its pawn, so the case names that host. */
	FNetPhysCaseContext Context;
	Context.Host = GetActorHostName();
	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return false;
	}
	if (bWithAsset)
	{
		Scenario.SettingsCheckId = TEXT("U-MAT-01.41");
		Scenario.ProbeCheckId = TEXT("U-MAT-01.42");
		Scenario.PawnCheckId = TEXT("U-MAT-01.43");
	}

	if (bWithAsset)
	{
		UNetworkPhysicsSettingsDataAsset* Asset = NewSettingsAsset();
		Scenario.AssetKeeper = TStrongObjectPtr<UObject>(Asset);
		const FString Curve = DescribeAssetCurve(Asset);
		if (!Check(TEXT("U-MAT-01.30"), Curve == TEXT("(0,0,linear)(0.5,1,linear)(1,1,linear)"), FString::Printf(TEXT("a new settings data asset has the decay curve keys %s, expected (0,0), (0.5,1), (1,1), linear"), *Curve)))
		{
			return false;
		}
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Scenario.SpawnHandles.Add(Fixture.GetWorld(WorldIndex)->AddOnActorPreSpawnInitialization(FOnActorSpawned::FDelegate::CreateLambda([Asset](AActor* Actor)
			{
				AddSettingsComponentBeforeInitialization(Actor, Asset);
			})));
		}
	}

	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Scenario.Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Pawn = Scenario.Pawn;
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(Scenario.PawnCheckId, bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
	{
		return false;
	}
	Fixture.TickPhysicsFrames(30);
	Host.SetPawnMoveInput(Scenario.Pawn, FVector2D(HeldMove, 0.0));
	Fixture.TickPhysicsFrames(30);

	if (bWithAsset)
	{
		const ANetPhysTestPawn* ObserverPawn = FindPawn(Fixture.GetClientWorld(ObserverClient));
		const UNetworkPhysicsSettingsComponent* SettingsComponent = ObserverPawn ? ObserverPawn->FindComponentByClass<UNetworkPhysicsSettingsComponent>() : nullptr;
		const bool bHasPhysicsThreadSettings = SettingsComponent != nullptr && SettingsComponent->GetSettings_Internal().IsValid();
		if (!Check(TEXT("U-MAT-01.31"), bHasPhysicsThreadSettings, FString::Printf(TEXT("the observer's pawn has %s settings component and %s physics thread copy of the asset's settings, expected both"), SettingsComponent ? TEXT("a") : TEXT("no"), bHasPhysicsThreadSettings ? TEXT("a") : TEXT("no"))))
		{
			return false;
		}
	}

	const FReadLogRef ObserverLog = MakeShared<FReadLog, ESPMode::ThreadSafe>();
	const FReadLogRef ServerLog = MakeShared<FReadLog, ESPMode::ThreadSafe>();
	Scenario.ObserverLog = ObserverLog;
	Scenario.ServerLog = ServerLog;
	Scenario.ObserverSolver = GetWorldSolver(Fixture.GetClientWorld(ObserverClient));
	Scenario.ServerSolver = GetWorldSolver(Fixture.GetServerWorld());
	Scenario.ObserverProbe = AddProbe(Fixture.GetClientWorld(ObserverClient), ObserverLog);
	Scenario.ServerProbe = AddProbe(Fixture.GetServerWorld(), ServerLog);
	return Check(Scenario.ProbeCheckId, Scenario.ObserverProbe != nullptr && Scenario.ServerProbe != nullptr,
		FString::Printf(TEXT("the pawn's network physics component has a physics thread half on the observer (%d) and on the server (%d), expected both"), Scenario.ObserverProbe != nullptr ? 1 : 0, Scenario.ServerProbe != nullptr ? 1 : 0));
}

void FNetPhysUnitMathDecaySpec::ShutDownScenario(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario)
{
	if (Scenario.ObserverSolver != nullptr && Scenario.ObserverProbe != nullptr)
	{
		Scenario.ObserverSolver->UnregisterAndFreeSimCallbackObject_External(Scenario.ObserverProbe);
	}
	if (Scenario.ServerSolver != nullptr && Scenario.ServerProbe != nullptr)
	{
		Scenario.ServerSolver->UnregisterAndFreeSimCallbackObject_External(Scenario.ServerProbe);
	}
	Scenario.ObserverProbe = nullptr;
	Scenario.ServerProbe = nullptr;
	for (int32 WorldIndex = 0; WorldIndex < Scenario.SpawnHandles.Num(); ++WorldIndex)
	{
		if (const UWorld* World = Fixture.GetWorld(WorldIndex))
		{
			World->RemoveOnActorPreSpawnInitialization(Scenario.SpawnHandles[WorldIndex]);
		}
	}
	Scenario.SpawnHandles.Reset();
	/** The probes are freed on the physics thread's next step, while the components they read still exist. */
	Fixture.TickFrames(2);
}

UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayWindows FNetPhysUnitMathDecaySpec::RunWindow(UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayScenario& Scenario, const UE::NetPhysics::Tests::Private::UnitMathDecay::FDecayConfig& Config, int32 NumRisingSteps)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathDecay;

	FScopedNetPhysicsSettings& Settings = Fixture.GetSettings();
	bool bSet = Settings.SetInt(TEXT("np2.Resim.ApplyInputDecayOverSetTime"), Config.bOverSetTime ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.InputDecaySetTime"), Config.SetTimeSeconds);
	bSet &= Settings.SetInt(TEXT("np2.Resim.EnableLagScalingInputDecay"), Config.bLagScaling ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.InputDecayReferenceLagMs"), Config.ReferenceLagMs);
	bSet &= Settings.SetInt(TEXT("np2.Resim.ApplyInputDecaySimProxyInputAtRuntime"), Config.bApplyRuntimeDecay ? 1 : 0);
	bSet &= Settings.SetFloat(TEXT("np2.Resim.InputDecaySimProxyInputAtRuntime"), Config.RuntimeDecay);
	bSet &= Settings.SetInt(TEXT("np2.Resim.EnableLagScalingSimProxyRuntimeInputDecay"), Config.bRuntimeLagScaling ? 1 : 0);
	Check(Scenario.SettingsCheckId, bSet, FString::Printf(TEXT("the console variables of the row could not all be set: %s"), *FString::Join(Settings.GetErrors(), TEXT("; "))));

	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 FromObserverRead = Scenario.ObserverLog->Num();
	const int32 FromServerRead = Scenario.ServerLog->Num();
	const int32 FromRow = Fixture.GetHost().GetPawnCallbackRows(Scenario.Pawn, ObserverWorld).Num();
	FDecayNeeds Needs;
	Needs.MinPredictingSteps = NumRisingSteps != INDEX_NONE ? 3 : 0;
	Needs.MinRisingSteps = FMath::Max(NumRisingSteps, 0);
	for (int32 FrameIndex = 0; FrameIndex < MaxWindowFrames; ++FrameIndex)
	{
		const bool bHasNeededSteps = HasNeededSteps(*Scenario.ObserverLog, FromObserverRead, Config, Needs);
		if (bHasNeededSteps && FrameIndex >= WindowFrames)
		{
			break;
		}
		if (!bHasNeededSteps)
		{
			Fixture.RequestResim(Scenario.Pawn, ObserverClient, ResimDepth);
		}
		Fixture.TickFrames(1);
	}

	FDecayWindows Windows;
	Windows.Observer = JudgeReads(*Scenario.ObserverLog, FromObserverRead, Config);
	Windows.Server = JudgeReads(*Scenario.ServerLog, FromServerRead, Config);
	JudgeAppliedInputs(Fixture.GetHost().GetPawnCallbackRows(Scenario.Pawn, ObserverWorld), FromRow, Windows.Observer);
	return Windows;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
