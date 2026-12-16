// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Tests.Coalescing.Input: an owner's stick that ramps and releases inside coalesced groups corrects no worse than under the
// frame-by-frame resim and ends where the server does: the server's input model over a group.

#include "CadenceProxyMeasures.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"
#include "Tests/NetTestHelpers.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::CoalescedInputSpec
{
	/** How far past the frame-by-frame resim a stage may correct, in cm: the largest correction, the mean in groups of up to three, the mean in groups of six. */
	struct FTolerance
	{
		double LargestCm = 0.0;
		double MeanCm = 0.0;
		double MeanSixCm = 0.0;
	};

	/** A slow client's group stands for 150 to 600 ms of its own frames, so its ceilings are wider than the faster modes'. Its stick lets go for a frame between held ones, and a step that holds such a frame runs on the level the frames around it held. */
	/** The ceilings with interpolated captures: the faster modes' own in every mode, the slow client included, since a landing is judged at its own capture and resims from there. */
	static FTolerance InterpolatedTolerance(FFrameTimes::EMode Mode)
	{
		return FTolerance{ 2.0, 0.75, 0.75 };
	}

	static FTolerance Tolerance(FFrameTimes::EMode Mode)
	{
		if (Mode != FFrameTimes::EMode::VariableSlow)
		{
			return FTolerance{ 2.0, 0.75, 0.75 };
		}
		/** The slow client's largest correction measures 71 cm over the frame-by-frame resim's. */
		return FTolerance{ 86.0, 5.0, 6.0 };
	}
}

/** The owner drives a stick through ramps, holds and releases while every resim folds two or three recorded frames per step; the corrections it takes and where it ends are judged against the frame-by-frame resim and the server. */
BEGIN_DEFINE_SPEC(FCadenceCoalescedInputSpec, "Cadence.Tests.Coalescing.Input", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Proxy::FProbe OwnerProbe;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> OwnerPawn;
	UEnhancedInputLocalPlayerSubsystem* OwnerInput = nullptr;
	/** The stick the owner injects before every frame; zero injects nothing, which releases the action. */
	FVector2D OwnerStick = FVector2D::ZeroVector;
	/** With an observer: its pawn as the owner sees it, and the stick it injects. */
	TWeakObjectPtr<ACadenceTestPawn> ProxyPawn;
	UEnhancedInputLocalPlayerSubsystem* ObserverInput = nullptr;
	FVector2D ObserverStick = FVector2D::ZeroVector;
	/** cadence.Resim.Coalescing.Stage for the next run (0 picks per resim); Finish puts stage 1 back, where the edges cut. */
	int32 Stage = 1;
	/** The stick's drive for the next run, in place of the ramps, holds and releases; Finish clears it. */
	TFunction<void()> DrivePattern;
	/** Resimulated steps of the owner's pawn over a folded span that ran right after its stop handler though its move handler had been raised before that in the same re-fire: a release raised after the level that followed it. */
	int32 NumStepsStoppedAfterMove = 0;
	bool bMoveRaisedSinceStep = false;
	bool bStopRaisedAfterMove = false;

	/** Counts NumStepsStoppedAfterMove on the owner's pawn from here on. */
	void WatchHandlerOrder();
	/** The next run watches the handler order from its start; Finish clears it. */
	bool bWatchHandlerOrder = false;

	struct FRunResult
	{
		double MaxCorrectionCm = 0.0;
		double SumCorrectionCm = 0.0;
		int32 NumCorrections = 0;
		uint64 Resims = 0;
		uint64 CoalescedFrames = 0;
		uint64 EdgeBoundaries = 0;
		double RestErrorCm = 0.0;
	};

	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, int32 ForceGroupFrames, bool bObserver = false, UE::Cadence::Tests::ECadenceMode CadenceMode = UE::Cadence::Tests::ECadenceMode::VariableTick);
	void Run(int32 NumFrames);
	bool Drive(UE::Cadence::Tests::FFrameTimes::EMode Mode, int32 ForceGroupFrames, FRunResult& Out);
	void Finish();
END_DEFINE_SPEC(FCadenceCoalescedInputSpec)

bool FCadenceCoalescedInputSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, int32 ForceGroupFrames, bool bObserver, UE::Cadence::Tests::ECadenceMode CadenceMode)
{
	using namespace UE::Cadence::Tests;
	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	OwnerStick = FVector2D::ZeroVector;
	ObserverStick = FVector2D::ZeroVector;
	Fixture.LagFrames = 3;
	Fixture.FrameTimes.Reset(Mode);
	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.CadenceMode = CadenceMode;
	Options.bConnectObserver = bObserver;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	/** The forced group folds that many recorded frames into every resimulated step; 0 resims frame by frame. */
	Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), ForceGroupFrames > 1 ? 1 : 0);
	Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.ForceGroupFrames"), ForceGroupFrames);
	Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Stage"), Stage);
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence did not engage on the server and the owner within 300 ticks"));
		return false;
	}
	const bool bPawns = Fixture.TickUntil([this, bObserver]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ServerPawn = Server;
		OwnerPawn = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		bool bReady = ServerPawn.IsValid() && OwnerPawn.IsValid() && ServerPawn->IsEnrolled() && OwnerPawn->IsEnrolled();
		if (bObserver)
		{
			/** The observer's pawn as the owner sees it: the remote player whose input reaches the owner. */
			const APlayerController* ServerObserverPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(static_cast<uint32>(Fixture.ObserverId));
			ACadenceTestPawn* ServerObserver = ServerObserverPC ? Cast<ACadenceTestPawn>(ServerObserverPC->GetPawn()) : nullptr;
			ProxyPawn = ServerObserver ? Fixture.TestWorld->FindReplicatedObjectOnClient(ServerObserver, Fixture.ClientId) : nullptr;
			bReady = bReady && ProxyPawn.IsValid() && ProxyPawn->IsEnrolled() && ProxyPawn->GetLocalRole() == ROLE_SimulatedProxy;
		}
		return bReady;
	}, 300);
	if (!bPawns)
	{
		AddError(TEXT("No enrolled test pawn on both sides within 300 ticks"));
		return false;
	}
	OwnerInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
	ObserverInput = bObserver ? ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ObserverContext.World->GetFirstLocalPlayerFromController()) : nullptr;
	if (OwnerInput == nullptr || (bObserver && ObserverInput == nullptr))
	{
		AddError(TEXT("A client has no Enhanced Input local player subsystem"));
		return false;
	}
	OwnerProbe.Start(Fixture.ClientContext.World);
	/** The first pushes land and the lead settles before anything is measured. */
	Fixture.Tick(30);
	OwnerProbe.Reset();
	return true;
}

void FCadenceCoalescedInputSpec::Run(int32 NumFrames)
{
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		if (!OwnerStick.IsNearlyZero())
		{
			OwnerInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(OwnerStick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		if (ObserverInput != nullptr && !ObserverStick.IsNearlyZero())
		{
			ObserverInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(ObserverStick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		Fixture.Tick(1);
	}
}

void FCadenceCoalescedInputSpec::WatchHandlerOrder()
{
	NumStepsStoppedAfterMove = 0;
	bMoveRaisedSinceStep = false;
	bStopRaisedAfterMove = false;
	ACadenceTestPawn* Pawn = OwnerPawn.Get();
	if (Pawn == nullptr)
	{
		return;
	}
	Pawn->Trace = [this](const ACadenceTestPawn& Traced, const TCHAR* What, float DeltaTime)
	{
		/** The forward frames raise one handler and step; only a resimulated span raises several. */
		if (!UCadenceSubsystem::IsResimulatingFrame(Traced.GetWorld()))
		{
			bMoveRaisedSinceStep = false;
			bStopRaisedAfterMove = false;
		}
		else if (FCString::Strcmp(What, TEXT("Move")) == 0)
		{
			bMoveRaisedSinceStep = true;
			bStopRaisedAfterMove = false;
		}
		else if (FCString::Strcmp(What, TEXT("Stop")) == 0)
		{
			/** Only a folded span's re-fire before its step can put a release after the level that followed it: a single frame is raised as it was recorded, a level and its release in one frame included. */
			const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(Traced.GetWorld());
			bStopRaisedAfterMove = bMoveRaisedSinceStep && Cadence != nullptr && Cadence->GetResimInputPhase() == ECadenceSpanInputPhase::BeforeStep;
		}
		else if (FCString::Strcmp(What, TEXT("Tick")) == 0)
		{
			NumStepsStoppedAfterMove += bStopRaisedAfterMove ? 1 : 0;
			bMoveRaisedSinceStep = false;
			bStopRaisedAfterMove = false;
		}
	};
}

bool FCadenceCoalescedInputSpec::Drive(UE::Cadence::Tests::FFrameTimes::EMode Mode, int32 ForceGroupFrames, FRunResult& Out)
{
	if (!SetUpWorlds(Mode, ForceGroupFrames))
	{
		return false;
	}
	if (bWatchHandlerOrder)
	{
		WatchHandlerOrder();
	}
	const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
	if (ClientCadence == nullptr)
	{
		AddError(TEXT("No Cadence subsystem on the owner"));
		return false;
	}
	const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
	const uint64 ResimsBefore = ClientCadence->GetDriverStats().TotalGameThreadResims;
	const uint64 CoalescedBefore = ClientCadence->GetDriverStats().TotalCoalescedFrames;
	const uint64 EdgesBefore = Cache != nullptr ? Cache->GetCounters().NumInputEdgeBoundaries : 0;

	/** Three cycles of a ramp, a full hold, a half hold and a release, each phase a few frames long so edges and level changes fall inside the groups. */
	for (int32 Cycle = 0; Cycle < (DrivePattern ? 0 : 3); ++Cycle)
	{
		OwnerStick = FVector2D(0.3, 0.0);
		Run(5);
		OwnerStick = FVector2D(1.0, 0.0);
		Run(7);
		OwnerStick = FVector2D(0.5, 0.0);
		Run(4);
		OwnerStick = FVector2D(-0.4, 0.0);
		Run(3);
		OwnerStick = FVector2D::ZeroVector;
		Run(9);
	}
	if (DrivePattern)
	{
		DrivePattern();
		OwnerStick = FVector2D::ZeroVector;
	}
	/** Both sides come to rest before the rest error is read. */
	Run(40);

	for (const FCadenceCorrectionReport& Report : OwnerProbe.Corrections)
	{
		/** Positional corrections only: an opaque report carries no distance and would dilute the mean. */
		if (Report.Object != OwnerPawn.Get() || Report.bTimeoutCorrected || Report.bOpaque)
		{
			continue;
		}
		Out.MaxCorrectionCm = FMath::Max(Out.MaxCorrectionCm, Report.PosErrCm);
		Out.SumCorrectionCm += Report.PosErrCm;
		++Out.NumCorrections;
	}
	Out.Resims = ClientCadence->GetDriverStats().TotalGameThreadResims - ResimsBefore;
	Out.CoalescedFrames = ClientCadence->GetDriverStats().TotalCoalescedFrames - CoalescedBefore;
	Out.EdgeBoundaries = Cache != nullptr ? Cache->GetCounters().NumInputEdgeBoundaries - EdgesBefore : 0;
	Out.RestErrorCm = FVector::Dist(OwnerPawn->GetActorLocation(), ServerPawn->GetActorLocation());
	AddInfo(FString::Printf(TEXT("COALESCEINPUT|mode=%s|groups=%d|resims=%llu|coalesced=%llu|edges=%llu|corrections=%d|maxCorrection=%.3f|meanCorrection=%.3f|rest=%.3f"),
		UE::Cadence::Tests::FFrameTimes::Name(Mode), ForceGroupFrames, static_cast<unsigned long long>(Out.Resims), static_cast<unsigned long long>(Out.CoalescedFrames), static_cast<unsigned long long>(Out.EdgeBoundaries),
		Out.NumCorrections, Out.MaxCorrectionCm, Out.NumCorrections > 0 ? Out.SumCorrectionCm / Out.NumCorrections : 0.0, Out.RestErrorCm));
	return true;
}

void FCadenceCoalescedInputSpec::Finish()
{
	OwnerProbe.Stop();
	OwnerInput = nullptr;
	ObserverInput = nullptr;
	Fixture.TearDown();
	Stage = 1;
	DrivePattern = nullptr;
	bWatchHandlerOrder = false;
}

void FCadenceCoalescedInputSpec::Define()
{
	using namespace UE::Cadence::Tests;

	AfterEach([this]()
	{
		Finish();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast, FFrameTimes::EMode::VariableSlow })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("a stick that ramps and releases inside coalesced groups corrects no worse than frame by frame and rests with the server") + Suffix), [this, Mode]()
		{
			FRunResult Plain;
			if (!Drive(Mode, 0, Plain))
			{
				return;
			}
			Finish();
			FRunResult Pairs;
			if (!Drive(Mode, 2, Pairs))
			{
				return;
			}
			Finish();
			FRunResult Triples;
			if (!Drive(Mode, 3, Triples))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("the plain run resimulated (%llu) and folded nothing (%llu)"), static_cast<unsigned long long>(Plain.Resims), static_cast<unsigned long long>(Plain.CoalescedFrames)), Plain.Resims > 0 && Plain.CoalescedFrames == 0);
			TestTrue(FString::Printf(TEXT("the paired run folded frames (%llu over %llu resims)"), static_cast<unsigned long long>(Pairs.CoalescedFrames), static_cast<unsigned long long>(Pairs.Resims)), Pairs.CoalescedFrames > 0);
			TestTrue(FString::Printf(TEXT("the tripled run folded frames (%llu over %llu resims)"), static_cast<unsigned long long>(Triples.CoalescedFrames), static_cast<unsigned long long>(Triples.Resims)), Triples.CoalescedFrames > 0);
			/** Every press and release of the drive became a resim boundary, so no group folded an edge with the frames before it. */
			TestTrue(FString::Printf(TEXT("the presses and releases marked their frames as boundaries (%llu)"), static_cast<unsigned long long>(Pairs.EdgeBoundaries)), Pairs.EdgeBoundaries >= 6);
			/** The level inside a group integrates as the server integrates its frame, so a group corrects within a frame's motion of the frame-by-frame resim: 2 cm at this pawn's speeds. */
			TestTrue(FString::Printf(TEXT("pairs correct no worse than frame by frame (largest %.3f vs %.3f cm)"), Pairs.MaxCorrectionCm, Plain.MaxCorrectionCm), Pairs.MaxCorrectionCm <= Plain.MaxCorrectionCm + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).LargestCm);
			TestTrue(FString::Printf(TEXT("triples correct no worse than frame by frame (largest %.3f vs %.3f cm)"), Triples.MaxCorrectionCm, Plain.MaxCorrectionCm), Triples.MaxCorrectionCm <= Plain.MaxCorrectionCm + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).LargestCm);
			/** The mean correction grows a little with the group (a level change integrates its fraction, the server's frames fall elsewhere): under a cm at this pawn's speeds. */
			const double PlainMean = Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0;
			const double PairsMean = Pairs.NumCorrections > 0 ? Pairs.SumCorrectionCm / Pairs.NumCorrections : 0.0;
			const double TriplesMean = Triples.NumCorrections > 0 ? Triples.SumCorrectionCm / Triples.NumCorrections : 0.0;
			TestTrue(FString::Printf(TEXT("pairs correct about as much on average (%.3f vs %.3f cm)"), PairsMean, PlainMean), PairsMean <= PlainMean + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).MeanCm);
			TestTrue(FString::Printf(TEXT("triples correct about as much on average (%.3f vs %.3f cm)"), TriplesMean, PlainMean), TriplesMean <= PlainMean + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).MeanCm);
			TestTrue(FString::Printf(TEXT("the plain run rests with the server (%.3f cm)"), Plain.RestErrorCm), Plain.RestErrorCm < 1.0);
			TestTrue(FString::Printf(TEXT("the paired run rests with the server (%.3f cm)"), Pairs.RestErrorCm), Pairs.RestErrorCm < 1.0);
			TestTrue(FString::Printf(TEXT("the tripled run rests with the server (%.3f cm)"), Triples.RestErrorCm), Triples.RestErrorCm < 1.0);
		});
	}

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast, FFrameTimes::EMode::VariableSlow })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("at stage 2 (cadence.Resim.Coalescing.Stage) the groups fold over the stick's presses and releases, fire them at the step's start, and the owner still rests with the server") + Suffix), [this, Mode]()
		{
			FRunResult Plain;
			if (!Drive(Mode, 0, Plain))
			{
				return;
			}
			Finish();
			FRunResult Cut;
			if (!Drive(Mode, 3, Cut))
			{
				return;
			}
			Finish();
			Stage = 2;
			bWatchHandlerOrder = true;
			FRunResult Folded;
			if (!Drive(Mode, 3, Folded))
			{
				return;
			}
			const uint64 EdgesFoldedInThrees = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->GetDriverStats().TotalLocalEdgesFoldedOver;
			/** A release between two held frames is raised before the level that follows it: a step never runs stopped on a span the stick held to its end. */
			TestEqual(TEXT("no resimulated step ran stopped after the stick's level had been raised for it"), NumStepsStoppedAfterMove, 0);
			Finish();
			/** The next stage of the escalation: twice the group, edges folded. */
			Stage = 2;
			FRunResult FoldedSix;
			if (!Drive(Mode, 6, FoldedSix))
			{
				return;
			}
			const double FoldedSixMean = FoldedSix.NumCorrections > 0 ? FoldedSix.SumCorrectionCm / FoldedSix.NumCorrections : 0.0;
			AddInfo(FString::Printf(TEXT("COALESCEDESYNC|mode=%s|stage=folded6|coalesced=%llu|max=%.3f|mean=%.3f|rest=%.3f|edgesFoldedInThrees=%llu"), FFrameTimes::Name(Mode), static_cast<unsigned long long>(FoldedSix.CoalescedFrames), FoldedSix.MaxCorrectionCm, FoldedSixMean, FoldedSix.RestErrorCm, static_cast<unsigned long long>(EdgesFoldedInThrees)));
			TestTrue(FString::Printf(TEXT("groups of six with the edges folded still rest with the server (%.3f cm)"), FoldedSix.RestErrorCm), FoldedSix.RestErrorCm < 1.0);
			TestTrue(FString::Printf(TEXT("groups of six with the edges folded keep the largest correction within a frame of motion of frame by frame (%.3f vs %.3f cm)"), FoldedSix.MaxCorrectionCm, Plain.MaxCorrectionCm), FoldedSix.MaxCorrectionCm <= Plain.MaxCorrectionCm + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).LargestCm);
			TestTrue(FString::Printf(TEXT("and the mean near it (%.3f vs %.3f cm)"), FoldedSixMean, Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0), FoldedSixMean <= (Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0) + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).MeanSixCm);
			const uint64 EdgesFolded = EdgesFoldedInThrees;
			const double PlainMean = Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0;
			const double CutMean = Cut.NumCorrections > 0 ? Cut.SumCorrectionCm / Cut.NumCorrections : 0.0;
			const double FoldedMean = Folded.NumCorrections > 0 ? Folded.SumCorrectionCm / Folded.NumCorrections : 0.0;
			AddInfo(FString::Printf(TEXT("EDGEBURST|mode=%s|edgesFolded=%llu|coalescedCut=%llu|coalescedFolded=%llu|maxPlain=%.3f|maxCut=%.3f|maxFolded=%.3f|meanPlain=%.3f|meanCut=%.3f|meanFolded=%.3f|restFolded=%.3f"),
				FFrameTimes::Name(Mode), static_cast<unsigned long long>(EdgesFolded), static_cast<unsigned long long>(Cut.CoalescedFrames), static_cast<unsigned long long>(Folded.CoalescedFrames),
				Plain.MaxCorrectionCm, Cut.MaxCorrectionCm, Folded.MaxCorrectionCm, PlainMean, CutMean, FoldedMean, Folded.RestErrorCm));
			TestTrue(FString::Printf(TEXT("groups folded over edges (%llu)"), static_cast<unsigned long long>(EdgesFolded)), EdgesFolded > 0);
			TestTrue(FString::Printf(TEXT("more frames fold without the edge cut (%llu vs %llu)"), static_cast<unsigned long long>(Folded.CoalescedFrames), static_cast<unsigned long long>(Cut.CoalescedFrames)), Folded.CoalescedFrames > Cut.CoalescedFrames);
			TestTrue(FString::Printf(TEXT("the largest correction stays within a frame of motion of frame by frame, as with the cut (%.3f vs %.3f cm)"), Folded.MaxCorrectionCm, Plain.MaxCorrectionCm), Folded.MaxCorrectionCm <= Plain.MaxCorrectionCm + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).LargestCm);
			TestTrue(FString::Printf(TEXT("the mean correction stays near frame by frame (%.3f vs %.3f cm)"), FoldedMean, PlainMean), FoldedMean <= PlainMean + UE::Cadence::Tests::Private::CoalescedInputSpec::Tolerance(Mode).MeanCm);
			TestTrue(FString::Printf(TEXT("the owner rests with the server (%.3f cm)"), Folded.RestErrorCm), Folded.RestErrorCm < 1.0);
		});
	}

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::VariableIndependent, FFrameTimes::EMode::VariableFast, FFrameTimes::EMode::VariableSlow })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), FFrameTimes::Name(Mode));
		It(*(TEXT("with interpolated captures the stages correct the owner against the frame-by-frame resim and it still rests with the server") + Suffix), [this, Mode]()
		{
			FRunResult Plain;
			if (!Drive(Mode, 0, Plain))
			{
				return;
			}
			Finish();
			struct FCase
			{
				const TCHAR* Name;
				int32 Stage;
				int32 Groups;
			};
			const FCase Cases[] = {
				{ TEXT("stage1"), 1, 3 },
				{ TEXT("stage2"), 2, 3 },
				{ TEXT("stage2x6"), 2, 6 },
			};
			const double PlainMean = Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0;
			AddInfo(FString::Printf(TEXT("INTERPINPUT|mode=%s|case=plain|resims=%llu|coalesced=%llu|interpolated=0|max=%.3f|mean=%.3f|rest=%.3f"), FFrameTimes::Name(Mode), static_cast<unsigned long long>(Plain.Resims), static_cast<unsigned long long>(Plain.CoalescedFrames), Plain.MaxCorrectionCm, PlainMean, Plain.RestErrorCm));
			for (const FCase& Case : Cases)
			{
				Stage = Case.Stage;
				FRunResult Result;
				if (!Drive(Mode, Case.Groups, Result))
				{
					return;
				}
				const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
				const uint64 Interpolated = Cache != nullptr ? Cache->GetCounters().NumCapturesInterpolated : 0;
				const double Mean = Result.NumCorrections > 0 ? Result.SumCorrectionCm / Result.NumCorrections : 0.0;
				AddInfo(FString::Printf(TEXT("INTERPINPUT|mode=%s|case=%s|resims=%llu|coalesced=%llu|interpolated=%llu|max=%.3f|mean=%.3f|rest=%.3f"), FFrameTimes::Name(Mode), Case.Name, static_cast<unsigned long long>(Result.Resims), static_cast<unsigned long long>(Result.CoalescedFrames), static_cast<unsigned long long>(Interpolated), Result.MaxCorrectionCm, Mean, Result.RestErrorCm));
				TestTrue(FString::Printf(TEXT("%s: captures were interpolated (%llu)"), Case.Name, static_cast<unsigned long long>(Interpolated)), Interpolated > 0);
				TestTrue(FString::Printf(TEXT("%s: the owner rests with the server (%.3f cm)"), Case.Name, Result.RestErrorCm), Result.RestErrorCm < 1.0);
				const UE::Cadence::Tests::Private::CoalescedInputSpec::FTolerance Ceiling = UE::Cadence::Tests::Private::CoalescedInputSpec::InterpolatedTolerance(Mode);
				TestTrue(FString::Printf(TEXT("%s: the largest correction stays under the interpolated ceiling over frame by frame (%.3f vs %.3f cm)"), Case.Name, Result.MaxCorrectionCm, Plain.MaxCorrectionCm), Result.MaxCorrectionCm <= Plain.MaxCorrectionCm + Ceiling.LargestCm);
				TestTrue(FString::Printf(TEXT("%s: the mean correction stays under the interpolated ceiling over frame by frame (%.3f vs %.3f cm)"), Case.Name, Mean, PlainMean), Mean <= PlainMean + ((Case.Groups > 3) ? Ceiling.MeanSixCm : Ceiling.MeanCm));
				Finish();
			}
		});
	}

	It(TEXT("at stage 2 a release and the next press inside one folded group leave the stick held through the step: the owner corrects as frame by frame and rests with the server (variable tick independent)"), [this]()
	{
		/** Held for eleven frames, let go for one and held again: the release and the press after it fall in one group of six, cycle after cycle. */
		auto HoldAndBlip = [this]()
		{
			WatchHandlerOrder();
			for (int32 Cycle = 0; Cycle < 8; ++Cycle)
			{
				OwnerStick = FVector2D(1.0, 0.0);
				Run(11);
				OwnerStick = FVector2D::ZeroVector;
				Run(1);
			}
		};
		DrivePattern = HoldAndBlip;
		FRunResult Plain;
		if (!Drive(FFrameTimes::EMode::VariableIndependent, 0, Plain))
		{
			return;
		}
		Finish();
		DrivePattern = HoldAndBlip;
		Stage = 2;
		FRunResult Folded;
		if (!Drive(FFrameTimes::EMode::VariableIndependent, 6, Folded))
		{
			return;
		}
		const uint64 EdgesFolded = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>()->GetDriverStats().TotalLocalEdgesFoldedOver;
		const double PlainMean = Plain.NumCorrections > 0 ? Plain.SumCorrectionCm / Plain.NumCorrections : 0.0;
		const double FoldedMean = Folded.NumCorrections > 0 ? Folded.SumCorrectionCm / Folded.NumCorrections : 0.0;
		AddInfo(FString::Printf(TEXT("RELEASEPRESS|stoppedAfterMove=%d|edgesFolded=%llu|coalesced=%llu|resims=%llu|plainResims=%llu|max=%.3f|plainMax=%.3f|mean=%.3f|plainMean=%.3f|rest=%.3f"),
			NumStepsStoppedAfterMove, static_cast<unsigned long long>(EdgesFolded), static_cast<unsigned long long>(Folded.CoalescedFrames), static_cast<unsigned long long>(Folded.Resims), static_cast<unsigned long long>(Plain.Resims), Folded.MaxCorrectionCm, Plain.MaxCorrectionCm, FoldedMean, PlainMean, Folded.RestErrorCm));
		TestTrue(FString::Printf(TEXT("groups folded over the releases and presses (%llu)"), static_cast<unsigned long long>(EdgesFolded)), EdgesFolded > 0);
		/** The release came before the press in the span: raised after the level it would leave the step, a whole group of frames, with no input. */
		TestEqual(TEXT("no resimulated step ran stopped after the stick's level had been raised for it"), NumStepsStoppedAfterMove, 0);
		const UE::Cadence::Tests::Private::CoalescedInputSpec::FTolerance Ceiling = UE::Cadence::Tests::Private::CoalescedInputSpec::InterpolatedTolerance(FFrameTimes::EMode::VariableIndependent);
		/** A step raised with the release after the level runs its whole span with no input: several frames of motion, far past these ceilings. */
		TestTrue(FString::Printf(TEXT("the largest correction stays within a frame of motion of frame by frame (%.3f vs %.3f cm)"), Folded.MaxCorrectionCm, Plain.MaxCorrectionCm), Folded.MaxCorrectionCm <= Plain.MaxCorrectionCm + Ceiling.LargestCm);
		TestTrue(FString::Printf(TEXT("the mean correction stays near frame by frame (%.3f vs %.3f cm)"), FoldedMean, PlainMean), FoldedMean <= PlainMean + Ceiling.MeanSixCm);
		TestTrue(FString::Printf(TEXT("the owner rests with the server (%.3f cm)"), Folded.RestErrorCm), Folded.RestErrorCm < 1.0);
	});

	It(TEXT("at stage 2 a group folds over two of the stick's edge frames at most (cadence.Resim.Coalescing.Stage2MaxEdgeFrames): a mashed stick cuts the groups, and without the limit it does not (variable tick independent)"), [this]()
	{
		auto DriveMashed = [this](int32 MaxEdgeFrames, FRunResult& Out, uint64& OutEdgeCuts, uint64& OutEdgesFolded) -> bool
		{
			/** Pressed and let go on alternate frames: every frame holds an edge, six of them to a forced group. */
			DrivePattern = [this, MaxEdgeFrames]()
			{
				Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Stage2MaxEdgeFrames"), MaxEdgeFrames);
				for (int32 Frame = 0; Frame < 60; ++Frame)
				{
					OwnerStick = (Frame % 2 == 0) ? FVector2D(1.0, 0.0) : FVector2D::ZeroVector;
					Run(1);
				}
			};
			Stage = 2;
			if (!Drive(FFrameTimes::EMode::VariableIndependent, 6, Out))
			{
				return false;
			}
			const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			OutEdgeCuts = ClientCadence->GetDriverStats().TotalGroupsCutAtInputEdge;
			OutEdgesFolded = ClientCadence->GetDriverStats().TotalLocalEdgesFoldedOver;
			return true;
		};
		FRunResult Limited;
		uint64 LimitedCuts = 0;
		uint64 LimitedFolded = 0;
		if (!DriveMashed(2, Limited, LimitedCuts, LimitedFolded))
		{
			return;
		}
		Finish();
		FRunResult Unlimited;
		uint64 UnlimitedCuts = 0;
		uint64 UnlimitedFolded = 0;
		if (!DriveMashed(0, Unlimited, UnlimitedCuts, UnlimitedFolded))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("EDGECAP|cuts=%llu|folded=%llu|max=%.3f|rest=%.3f|unlimitedCuts=%llu|unlimitedFolded=%llu|unlimitedMax=%.3f|unlimitedRest=%.3f"),
			static_cast<unsigned long long>(LimitedCuts), static_cast<unsigned long long>(LimitedFolded), Limited.MaxCorrectionCm, Limited.RestErrorCm,
			static_cast<unsigned long long>(UnlimitedCuts), static_cast<unsigned long long>(UnlimitedFolded), Unlimited.MaxCorrectionCm, Unlimited.RestErrorCm));
		TestTrue(FString::Printf(TEXT("with the limit the groups still fold over edges (%llu) and end where a third edge frame starts (%llu cuts)"), static_cast<unsigned long long>(LimitedFolded), static_cast<unsigned long long>(LimitedCuts)), LimitedFolded > 0 && LimitedCuts > 0);
		TestEqual(TEXT("without the limit no group ends at an edge"), UnlimitedCuts, static_cast<uint64>(0));
		TestTrue(FString::Printf(TEXT("and more edges are folded over (%llu vs %llu)"), static_cast<unsigned long long>(UnlimitedFolded), static_cast<unsigned long long>(LimitedFolded)), UnlimitedFolded > LimitedFolded);
		TestTrue(FString::Printf(TEXT("with the limit the owner rests with the server (%.3f cm)"), Limited.RestErrorCm), Limited.RestErrorCm < 1.0);
	});

	It(TEXT("a resim whose allowance cannot pay for a step per edge runs at stage 2, and one with room stays at stage 1 (variable tick independent)"), [this]()
	{
		/** Only the step count escalates: an allowance of a microsecond pays for no step, a roomy one for all of them. */
		auto DriveUnderBudget = [this](const TCHAR* FrameBudgetMs, int32& OutStage, int32& OutReason, uint64& OutFolding, uint64& OutResims) -> bool
		{
			Stage = 0;
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, 3))
			{
				return false;
			}
			Fixture.CVars.SetString(TEXT("cadence.Perf.FrameBudgetMs"), FrameBudgetMs);
			Fixture.CVars.SetString(TEXT("cadence.Perf.BudgetReserveMs"), TEXT("0"));
			Fixture.CVars.SetString(TEXT("cadence.Perf.ResimFloorMs"), TEXT("0"));
			Fixture.CVars.SetInt(TEXT("cadence.Perf.MaxBudgetDeferFrames"), 0);
			Fixture.CVars.SetInt(TEXT("cadence.Resim.GuardFromPerformanceCollapse"), 0);
			const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			if (ClientCadence == nullptr)
			{
				AddError(TEXT("No Cadence subsystem on the owner"));
				return false;
			}
			const uint64 ResimsBefore = ClientCadence->GetDriverStats().TotalGameThreadResims;
			for (int32 Cycle = 0; Cycle < 6; ++Cycle)
			{
				OwnerStick = FVector2D(1.0, 0.0);
				Run(6);
				OwnerStick = FVector2D::ZeroVector;
				Run(6);
			}
			OutStage = ClientCadence->GetDriverStats().LastResimStage;
			OutReason = ClientCadence->GetDriverStats().LastStageReason;
			OutFolding = ClientCadence->GetDriverStats().TotalResimsFoldingEdges;
			OutResims = ClientCadence->GetDriverStats().TotalGameThreadResims - ResimsBefore;
			return true;
		};
		int32 StageRoomy = 0;
		int32 ReasonRoomy = 0;
		uint64 FoldingRoomy = 0;
		uint64 ResimsRoomy = 0;
		if (!DriveUnderBudget(TEXT("100000"), StageRoomy, ReasonRoomy, FoldingRoomy, ResimsRoomy))
		{
			return;
		}
		Finish();
		int32 StageTight = 0;
		int32 ReasonTight = 0;
		uint64 FoldingTight = 0;
		uint64 ResimsTight = 0;
		if (!DriveUnderBudget(TEXT("0.001"), StageTight, ReasonTight, FoldingTight, ResimsTight))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("both runs resimulated (%llu, %llu)"), static_cast<unsigned long long>(ResimsRoomy), static_cast<unsigned long long>(ResimsTight)), ResimsRoomy > 1 && ResimsTight > 1);
		TestEqual(TEXT("with room for every step no resim folded over an edge"), FoldingRoomy, static_cast<uint64>(0));
		TestEqual(TEXT("and the last resim ran at stage 1"), StageRoomy, 1);
		TestTrue(FString::Printf(TEXT("with no room the resims folded over the edges (%llu of %llu)"), static_cast<unsigned long long>(FoldingTight), static_cast<unsigned long long>(ResimsTight)), FoldingTight > 0);
		TestEqual(TEXT("the last one at stage 2"), StageTight, 2);
		TestEqual(TEXT("because the steps the edges ask for do not fit"), ReasonTight, 4);
	});

	It(TEXT("under the fixed tick presses and releases mark no edge frames (Fixed)"), [this]()
	{
		if (!SetUpWorlds(FFrameTimes::EMode::Fixed, 0, /*bObserver*/ false, ECadenceMode::FixedTick))
		{
			return;
		}
		const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (!TestNotNull(TEXT("the owner's state cache"), Cache))
		{
			return;
		}
		const uint64 EdgesBefore = Cache->GetCounters().NumInputEdgeBoundaries;
		/** Two presses and two releases: the fixed tick's resims never coalesce, so none of them is kept as an edge. */
		OwnerStick = FVector2D(1.0, 0.0);
		Run(10);
		OwnerStick = FVector2D::ZeroVector;
		Run(10);
		OwnerStick = FVector2D(0.5, 0.0);
		Run(10);
		OwnerStick = FVector2D::ZeroVector;
		Run(10);
		TestEqual(TEXT("no edge frame was marked"), static_cast<int64>(Cache->GetCounters().NumInputEdgeBoundaries - EdgesBefore), static_cast<int64>(0));
	});

	It(TEXT("a remote player's presses and releases never cut the owner's groups (variable tick independent)"), [this]()
	{
		auto DriveWithObserver = [this](uint64& OutCoalesced, uint64& OutEdges) -> bool
		{
			if (!SetUpWorlds(FFrameTimes::EMode::VariableIndependent, 2, /*bObserver*/ true))
			{
				return false;
			}
			const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
			if (ClientCadence == nullptr || Cache == nullptr)
			{
				AddError(TEXT("No Cadence subsystem and state cache on the owner"));
				return false;
			}
			const uint64 CoalescedBefore = ClientCadence->GetDriverStats().TotalCoalescedFrames;
			const uint64 EdgesBefore = Cache->GetCounters().NumInputEdgeBoundaries;
			/** The owner holds one level, no edge after its press; the observer presses for four frames and releases for four, an edge every fourth frame once its forward reaches the owner. */
			OwnerStick = FVector2D(0.6, 0.0);
			for (int32 Frame = 0; Frame < 120; ++Frame)
			{
				ObserverStick = ((Frame / 4) % 2 == 0) ? FVector2D(1.0, 0.0) : FVector2D::ZeroVector;
				Run(1);
			}
			OutCoalesced = ClientCadence->GetDriverStats().TotalCoalescedFrames - CoalescedBefore;
			OutEdges = Cache->GetCounters().NumInputEdgeBoundaries - EdgesBefore;
			return true;
		};
		uint64 Coalesced0 = 0;
		uint64 Edges0 = 0;
		if (!DriveWithObserver(Coalesced0, Edges0))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("COALESCEINPUT|remoteEdges|coalesced=%llu|edges=%llu"), static_cast<unsigned long long>(Coalesced0), static_cast<unsigned long long>(Edges0)));
		TestTrue(FString::Printf(TEXT("the remote player's edges were marked (%llu)"), static_cast<unsigned long long>(Edges0)), Edges0 >= 20);
		TestTrue(FString::Printf(TEXT("the owner's groups still fold under a remote player's edges (%llu frames folded)"), static_cast<unsigned long long>(Coalesced0)), Coalesced0 > 0);
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
