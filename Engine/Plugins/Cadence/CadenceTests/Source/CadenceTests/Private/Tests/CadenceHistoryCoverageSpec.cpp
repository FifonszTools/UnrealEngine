// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// How deep a correction can reach: inside the history budget it rewinds and replays, past it the source is corrected at the head once and the cache warns.

#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::HistoryCoverageSpec
{
	/** What the client's resims and corrections did while a scenario ran, with each replay's reach in seconds read off the frame metas. */
	struct FReachProbe
	{
		void Start(const UWorld* InClientWorld)
		{
			ClientWorld = InClientWorld;
			ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
			{
				if (Report.World != ClientWorld || Report.bSkipped || Report.ResimulatedFrames <= 0)
				{
					return;
				}
				++NumResims;
				const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(ClientWorld);
				const FCadenceFrameMeta* RewindMeta = StateCache ? StateCache->FindFrameMeta(Report.RewindFrame) : nullptr;
				if (RewindMeta != nullptr && ClientWorld != nullptr)
				{
					DeepestReachSeconds = FMath::Max(DeepestReachSeconds, ClientWorld->GetTimeSeconds() - RewindMeta->TimeSeconds);
				}
				DeepestReachFrames = FMath::Max(DeepestReachFrames, Report.ResimulatedFrames);
			});
			CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report)
			{
				if (Report.World != ClientWorld)
				{
					return;
				}
				++NumCorrections;
				NumTimeoutCorrections += Report.bTimeoutCorrected ? 1 : 0;
			});
		}

		void Stop()
		{
			UE::Cadence::Reports::OnResim().Remove(ResimHandle);
			UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
			ResimHandle.Reset();
			CorrectionHandle.Reset();
		}

		const UWorld* ClientWorld = nullptr;
		FDelegateHandle ResimHandle;
		FDelegateHandle CorrectionHandle;
		int32 NumResims = 0;
		int32 NumCorrections = 0;
		int32 NumTimeoutCorrections = 0;
		int32 DeepestReachFrames = 0;
		double DeepestReachSeconds = 0.0;
	};
}

/** Corrections held back by the network: inside the depth they replay, past it the owner is corrected at the head from its last real state and the cache warns. */
BEGIN_DEFINE_SPEC(FCadenceHistoryCoverageSpec, "Cadence.Tests.VariableFrame.HistoryCoverage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Private::HistoryCoverageSpec::FReachProbe Probe;
	UEnhancedInputLocalPlayerSubsystem* ClientInput = nullptr;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ClientPawn;

	/** Worlds under the variable tick with a pawn on both sides, LagFrames of hold-back each way, Mode's frame times and CaptureFractionsPerStep state captures per physics step. */
	bool SetUpScenario(UE::Cadence::Tests::FFrameTimes::EMode Mode, uint32 LagFrames, int32 CaptureFractionsPerStep);
	/** NumFrames frames of a held stick, the probe listening. */
	void Run(int32 NumFrames);
	/** One HISTORY record per scenario for the run log. */
	void Report(const TCHAR* Scenario);
	double HistoryDepthSeconds() const;
END_DEFINE_SPEC(FCadenceHistoryCoverageSpec)

bool FCadenceHistoryCoverageSpec::SetUpScenario(UE::Cadence::Tests::FFrameTimes::EMode Mode, uint32 LagFrames, int32 CaptureFractionsPerStep)
{
	using namespace UE::Cadence::Tests;
	/** One capture per step under the variable frame spaces captures wider than a frame, so frames share captures and the depth is the slots'. */
	Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.CacheFractionsPerFixedStep"), CaptureFractionsPerStep);
	FCadenceTestPawnParams Params;
	Params.bPushOpaque = true;
	ACadenceTestPawn::NextParams = Params;
	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	Fixture.LagFrames = LagFrames;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(400))
	{
		AddError(TEXT("Cadence did not engage on both sides within 400 ticks"));
		return false;
	}
	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Client = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ServerPawn = Server;
		ClientPawn = Client;
		return Server != nullptr && Client != nullptr && Server->IsEnrolled() && Client->IsEnrolled();
	}, 400);
	if (!bPawns)
	{
		AddError(TEXT("No enrolled test pawn on both sides within 400 ticks"));
		return false;
	}
	ClientInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
	if (ClientInput == nullptr)
	{
		AddError(TEXT("The client has no Enhanced Input local player subsystem"));
		return false;
	}
	/** A fast client runs several frames per tick and holds the stick through each of them. */
	Fixture.BeforeFastClientFrame = [this]()
	{
		if (ClientInput != nullptr)
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(FVector2D(1.0, 0.0)), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
	};
	/** The hold-back settles into the tick offset before anything is measured. */
	Fixture.Tick(static_cast<int32>(LagFrames) * 4 + 60);
	Probe = UE::Cadence::Tests::Private::HistoryCoverageSpec::FReachProbe();
	Probe.Start(Fixture.ClientContext.World);
	return true;
}

void FCadenceHistoryCoverageSpec::Run(int32 NumFrames)
{
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		if (ClientInput != nullptr)
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(FVector2D(1.0, 0.0)), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		Fixture.Tick(1);
	}
}

double FCadenceHistoryCoverageSpec::HistoryDepthSeconds() const
{
	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
	return Cadence ? Cadence->GetHistoryBudget().DepthSeconds : 0.0;
}

void FCadenceHistoryCoverageSpec::Report(const TCHAR* Scenario)
{
	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
	const int32 Offset = Cadence ? Cadence->GetClientTickOffset() : 0;
	AddInfo(FString::Printf(TEXT("HISTORY|scenario=%s|lag=%u|offset=%d|depth=%.2f|resims=%d|deepestFrames=%d|deepestSeconds=%.3f|corrections=%d|timed out=%d"),
		Scenario, Fixture.LagFrames, Offset, HistoryDepthSeconds(), Probe.NumResims, Probe.DeepestReachFrames, Probe.DeepestReachSeconds, Probe.NumCorrections, Probe.NumTimeoutCorrections));
}

void FCadenceHistoryCoverageSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		Probe.Stop();
		ClientInput = nullptr;
		Fixture.TearDown();
	});

	It("a correction held back inside the depth rewinds and replays", [this]()
	{
		if (!SetUpScenario(FFrameTimes::EMode::VariableIndependent, 14, 1))
		{
			return;
		}
		Run(120);
		Report(TEXT("Inside"));
		TestTrue(FString::Printf(TEXT("the held-back corrections replayed (%d replays)"), Probe.NumResims), Probe.NumResims > 0);
		TestTrue(FString::Printf(TEXT("the deepest replay reached %.3f s back, inside the %.2f s depth and past 0.3 s"), Probe.DeepestReachSeconds, HistoryDepthSeconds()),
			Probe.DeepestReachSeconds > 0.3 && Probe.DeepestReachSeconds <= HistoryDepthSeconds() + 0.05);
		TestEqual(TEXT("nothing was corrected at the head as aged out"), Probe.NumTimeoutCorrections, 0);
	});

	It("a correction held back past the depth is corrected at the head once per arrival and warned about", [this]()
	{
		AddExpectedMessage(TEXT("the oldest capture held"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0, false);
		if (!SetUpScenario(FFrameTimes::EMode::VariableIndependent, 40, 1))
		{
			return;
		}
		Run(120);
		Report(TEXT("Past"));
		TestTrue(FString::Printf(TEXT("corrections past the depth were applied at the head from the last real state (%d timed out of %d)"), Probe.NumTimeoutCorrections, Probe.NumCorrections), Probe.NumTimeoutCorrections > 0);
		TestTrue(FString::Printf(TEXT("no replay reached past the %.2f s depth (deepest %.3f s)"), HistoryDepthSeconds(), Probe.DeepestReachSeconds), Probe.DeepestReachSeconds <= HistoryDepthSeconds() + 0.05);
	});

	It("a fast client keeps the depth in seconds, not in frames", [this]()
	{
		if (!SetUpScenario(FFrameTimes::EMode::VariableFast, 14, 4))
		{
			return;
		}
		Run(120);
		Report(TEXT("Fast"));
		const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const int32 FrameRecords = Cadence ? Cadence->GetHistoryBudget().FrameRecords : 0;
		TestTrue(FString::Printf(TEXT("the held-back corrections replayed (%d replays)"), Probe.NumResims), Probe.NumResims > 0);
		TestTrue(FString::Printf(TEXT("the deepest replay reached %.3f s back through %d frames (%d frame records held)"), Probe.DeepestReachSeconds, Probe.DeepestReachFrames, FrameRecords), Probe.DeepestReachSeconds > 0.1);
		TestEqual(TEXT("nothing was corrected at the head as aged out"), Probe.NumTimeoutCorrections, 0);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
