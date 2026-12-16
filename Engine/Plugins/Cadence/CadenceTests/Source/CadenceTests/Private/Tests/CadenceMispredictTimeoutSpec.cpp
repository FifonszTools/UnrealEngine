// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceProxyMeasures.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"
#include "Tests/NetTestHelpers.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::MispredictTimeoutSpec
{
	static const TCHAR* ModeName(FFrameTimes::EMode Mode)
	{
		return Mode == FFrameTimes::EMode::Fixed ? TEXT("Fixed") : TEXT("VariableIndependent");
	}
}

/** A prediction the server never confirms, on a server that sends state only while it changes: an overshooting proxy and an owner-only change are corrected at the head from the last real state once unconfirmed, the other pawn's states or the server's own reported frames dating the silence. */
BEGIN_DEFINE_SPEC(FCadenceMispredictTimeoutSpec, "Cadence.Tests.VariableFrame.MispredictTimeout", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Proxy::FProbe OwnerProbe;
	UE::Cadence::Tests::Proxy::FProbe ObserverProbe;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> OwnerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ProxyPawn;
	TWeakObjectPtr<ACadenceTestPawn> ServerObserverPawn;
	UEnhancedInputLocalPlayerSubsystem* OwnerInput = nullptr;
	UEnhancedInputLocalPlayerSubsystem* ObserverInput = nullptr;
	/** The sticks each client injects before every frame; zero injects nothing, which releases the action. */
	FVector2D OwnerStick = FVector2D::ZeroVector;
	FVector2D ObserverStick = FVector2D::ZeroVector;

	/** Three worlds under Cadence with pawns that push state only while it changes; the first client's pawn found on all three sides. */
	bool SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bResimOnRemoteMispredict);
	void Run(int32 NumFrames);
	static int32 NumTimeoutCorrections(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object);
	/** The slot the first misprediction-timeout correction of Object landed at, Max when none did. */
	static uint64 FirstTimeoutLanding(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object);
	/** The slot the newest misprediction-timeout correction of Object landed at, Max when none did. */
	static uint64 NewestTimeoutLanding(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object);
	/** The frames the landing resimulated, which re-run the handler: from the landing to the head the correction was judged at. */
	static uint64 ResimulatedWindow(uint64 CorrectionHead, uint64 Landing);
	/** The nearest a pawn its handler keeps driving can come back to the server: the 12 cm of the stomp plus the drive over the frames the landing resimulated. */
	static double NearestAllowed(double DriftPerFrame, uint64 Resimulated);
	static FString Describe(const UE::Cadence::Tests::Proxy::FProbe& Probe);
END_DEFINE_SPEC(FCadenceMispredictTimeoutSpec)

bool FCadenceMispredictTimeoutSpec::SetUpWorlds(UE::Cadence::Tests::FFrameTimes::EMode Mode, bool bResimOnRemoteMispredict)
{
	using namespace UE::Cadence::Tests;
	FCadenceTestPawnParams Params;
	Params.bPushOnlyWhileMoving = true;
	ACadenceTestPawn::NextParams = Params;
	OwnerStick = FVector2D::ZeroVector;
	ObserverStick = FVector2D::ZeroVector;

	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	Fixture.CVars.SetInt(TEXT("cadence.StateCache.MispredictTimeout.Enable"), 1);
	/** A source corrected by the time limit over and over is what these cases set up, and each such source warns of it once. */
	AddExpectedMessagePlain(TEXT("times in a row with no state received in between"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	Fixture.CVars.SetInt(TEXT("cadence.Input.ResimOnRemoteMispredict"), bResimOnRemoteMispredict ? 1 : 0);
	/** CADENCE_TIMEOUT_DIAG in the environment: every arrival, misprediction-timeout correction and resim of every world in the log. */
	if (!FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_TIMEOUT_DIAG")).IsEmpty())
	{
		Fixture.CVars.SetInt(TEXT("cadence.Debug.LogStateCache"), 1);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.LogGTResim"), 1);
	}
	Fixture.LagFrames = 3;
	Fixture.FrameTimes.Reset(Mode);

	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	Options.bConnectObserver = true;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence didn't engage on the server, the owner and the observer within 300 ticks"));
		return false;
	}

	const bool bPawns = Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		const APlayerController* ServerObserverPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(static_cast<uint32>(Fixture.ObserverId));
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ServerPawn = Server;
		OwnerPawn = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ProxyPawn = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, static_cast<uint32>(Fixture.ObserverId)) : nullptr;
		ServerObserverPawn = ServerObserverPC ? Cast<ACadenceTestPawn>(ServerObserverPC->GetPawn()) : nullptr;
		return ServerPawn.IsValid() && OwnerPawn.IsValid() && ProxyPawn.IsValid() && ServerObserverPawn.IsValid()
			&& ServerPawn->IsEnrolled() && OwnerPawn->IsEnrolled() && ProxyPawn->IsEnrolled() && ServerObserverPawn->IsEnrolled() && ProxyPawn->GetLocalRole() == ROLE_SimulatedProxy;
	}, 300);
	if (!bPawns)
	{
		AddError(TEXT("No enrolled test pawn for both players on all sides within 300 ticks"));
		return false;
	}

	OwnerInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
	ObserverInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ObserverContext.World->GetFirstLocalPlayerFromController());
	if (OwnerInput == nullptr || ObserverInput == nullptr)
	{
		AddError(TEXT("A client has no Enhanced Input local player subsystem"));
		return false;
	}

	OwnerProbe.Start(Fixture.ClientContext.World);
	ObserverProbe.Start(Fixture.ObserverContext.World);
	/** The pawns' first pushes land and the leads settle before anything is measured. */
	Fixture.Tick(30);
	OwnerProbe.Reset();
	ObserverProbe.Reset();
	return true;
}

void FCadenceMispredictTimeoutSpec::Run(int32 NumFrames)
{
	for (int32 Index = 0; Index < NumFrames; ++Index)
	{
		if (!OwnerStick.IsNearlyZero())
		{
			OwnerInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(OwnerStick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		if (!ObserverStick.IsNearlyZero())
		{
			ObserverInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(ObserverStick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
		Fixture.Tick(1);
	}
}

int32 FCadenceMispredictTimeoutSpec::NumTimeoutCorrections(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object)
{
	int32 Num = 0;
	for (const FCadenceCorrectionReport& Correction : Probe.Corrections)
	{
		Num += (Correction.bTimeoutCorrected && Correction.Object == Object) ? 1 : 0;
	}
	return Num;
}

uint64 FCadenceMispredictTimeoutSpec::FirstTimeoutLanding(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object)
{
	for (const FCadenceCorrectionReport& Correction : Probe.Corrections)
	{
		if (Correction.bTimeoutCorrected && Correction.Object == Object)
		{
			return Correction.LocalFrame;
		}
	}
	return TNumericLimits<uint64>::Max();
}

uint64 FCadenceMispredictTimeoutSpec::NewestTimeoutLanding(const UE::Cadence::Tests::Proxy::FProbe& Probe, const UObject* Object)
{
	for (int32 Index = Probe.Corrections.Num() - 1; Index >= 0; --Index)
	{
		if (Probe.Corrections[Index].bTimeoutCorrected && Probe.Corrections[Index].Object == Object)
		{
			return Probe.Corrections[Index].LocalFrame;
		}
	}
	return TNumericLimits<uint64>::Max();
}

uint64 FCadenceMispredictTimeoutSpec::ResimulatedWindow(uint64 CorrectionHead, uint64 Landing)
{
	return (CorrectionHead != TNumericLimits<uint64>::Max() && Landing != TNumericLimits<uint64>::Max() && CorrectionHead > Landing) ? CorrectionHead - Landing : 0;
}

double FCadenceMispredictTimeoutSpec::NearestAllowed(double DriftPerFrame, uint64 Resimulated)
{
	return 12.0 + DriftPerFrame * static_cast<double>(Resimulated + 1);
}

FString FCadenceMispredictTimeoutSpec::Describe(const UE::Cadence::Tests::Proxy::FProbe& Probe)
{
	FString Text;
	for (const FCadenceCorrectionReport& Correction : Probe.Corrections)
	{
		Text += FString::Printf(TEXT(" [lf=%llu %s%s pos=%.1f]"), (unsigned long long)Correction.LocalFrame, *GetNameSafe(Correction.Object), Correction.bTimeoutCorrected ? TEXT(" timed out") : TEXT(""), Correction.PosErrCm);
	}
	return Text;
}

void FCadenceMispredictTimeoutSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::MispredictTimeoutSpec;

	AfterEach([this]()
	{
		OwnerProbe.Stop();
		ObserverProbe.Stop();
		OwnerInput = nullptr;
		ObserverInput = nullptr;
		ServerPawn.Reset();
		OwnerPawn.Reset();
		ProxyPawn.Reset();
		ServerObserverPawn.Reset();
		Fixture.TearDown();
		ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
	});

	for (const FFrameTimes::EMode Mode : { FFrameTimes::EMode::Fixed, FFrameTimes::EMode::VariableIndependent })
	{
		const FString Suffix = FString::Printf(TEXT(" (%s)"), ModeName(Mode));

		It(*(TEXT("a proxy that overshoots the owner's stop comes to rest at the stop with no server state for it") + Suffix), [this, Mode]()
		{
			/** The input mispredict resim off: the state path alone takes the overshoot back, an misprediction-timeout correction or a resim another source's state caused, which re-fires the release from the ring. */
			if (!SetUpWorlds(Mode, /*bResimOnRemoteMispredict*/ false))
			{
				return;
			}
			/** The observer's own pawn keeps moving: its states keep arriving on the observer and date the silence of the stopped proxy. */
			ObserverStick = FVector2D(0.0, 1.0);
			OwnerStick = FVector2D(1.0, 0.0);
			Run(45);
			OwnerStick = FVector2D::ZeroVector;
			Run(15);
			const double ServerStopX = ServerPawn->GetActorLocation().X;
			const double ProxyOvershootX = ProxyPawn->GetActorLocation().X;
			ObserverProbe.Reset();
			Run(90);
			AddInfo(FString::Printf(TEXT("TIMEOUT|proxy|server stop %.1f, proxy %.1f fifteen frames after the release, %.1f ninety frames later; corrections:%s"), ServerStopX, ProxyOvershootX, ProxyPawn->GetActorLocation().X, *Describe(ObserverProbe)));

			TestTrue(FString::Printf(TEXT("the server pawn stayed where it stopped (%.1f -> %.1f)"), ServerStopX, ServerPawn->GetActorLocation().X), FMath::IsNearlyEqual(ServerPawn->GetActorLocation().X, ServerStopX, 0.5));
			const double RestError = FMath::Abs(ProxyPawn->GetActorLocation().X - ServerPawn->GetActorLocation().X);
			TestTrue(FString::Printf(TEXT("the proxy rests within 3 cm of the server pawn (%.2f cm, overshot by %.1f, %d misprediction-timeout correction(s))"), RestError, ProxyOvershootX - ServerStopX, NumTimeoutCorrections(ObserverProbe, ProxyPawn.Get())), RestError < 3.0);
		});

		It(*(TEXT("a change only the owner predicts is corrected with no server state for it") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode, /*bResimOnRemoteMispredict*/ true))
			{
				return;
			}
			/** The observer's own pawn keeps moving to date the silence; the owner drives once, so a stamped server state stands as its baseline, then stops. */
			ObserverStick = FVector2D(0.0, 1.0);
			OwnerStick = FVector2D(1.0, 0.0);
			Run(30);
			OwnerStick = FVector2D::ZeroVector;
			Run(45);
			const double ServerX = ServerPawn->GetActorLocation().X;
			OwnerProbe.Reset();
			/** From here the server ignores the owner's stick: the owner predicts a drive from input it recorded, which every resim repeats, and the server never makes it. */
			ServerPawn->Params.bServerIgnoresInput = true;
			OwnerStick = FVector2D(1.0, 0.0);
			const UCadenceSubsystem* ClientDriver = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			const uint64 DriveStartFrame = ClientDriver ? ClientDriver->GetCadenceFrameNumber() : 0;
			bool bMoved = false;
			for (int32 Frame = 0; Frame < 60 && !bMoved; ++Frame)
			{
				Run(1);
				bMoved = OwnerPawn->GetActorLocation().X - ServerX > 30.0;
			}
			AddInfo(FString::Printf(TEXT("TIMEOUT|owner|server %.1f, owner %.1f once it moved, stick %.2f; corrections:%s"), ServerX, OwnerPawn->GetActorLocation().X, OwnerPawn->HeldInput.X, *Describe(OwnerProbe)));
			if (!TestTrue(FString::Printf(TEXT("the owner's pawn moved on the stick the server ignores (server %.1f, owner %.1f, stick %.2f)"), ServerX, OwnerPawn->GetActorLocation().X, OwnerPawn->HeldInput.X), bMoved))
			{
				return;
			}
			const uint64 DriveFrames = ClientDriver ? FMath::Max<uint64>(ClientDriver->GetCadenceFrameNumber() - DriveStartFrame, 1) : 1;
			const double DriftPerFrame = (OwnerPawn->GetActorLocation().X - ServerX) / static_cast<double>(DriveFrames);
			/** The stick stays held, so the owner predicts the drive again after every correction: the nearest it comes to the server shows the correction. */
			/** The nearest the pawn comes back, counted from the first misprediction-timeout correction on: the samples before it only drift away. */
			double Nearest = TNumericLimits<double>::Max();
			/** The deepest any correction landed below its head: frame times that differ move it by a frame from one correction to the next, and the nearest sample may follow any of them. */
			uint64 Resimulated = 0;
			int32 NumSeen = 0;
			for (int32 Frame = 0; Frame < 120; ++Frame)
			{
				Run(1);
				const int32 NumNow = NumTimeoutCorrections(OwnerProbe, OwnerPawn.Get());
				if (NumNow > NumSeen && ClientDriver != nullptr)
				{
					Resimulated = FMath::Max(Resimulated, ResimulatedWindow(ClientDriver->GetCadenceFrameNumber(), NewestTimeoutLanding(OwnerProbe, OwnerPawn.Get())));
					NumSeen = NumNow;
				}
				if (NumNow > 0)
				{
					Nearest = FMath::Min(Nearest, FMath::Abs(OwnerPawn->GetActorLocation().X - ServerX));
				}
			}
			AddInfo(FString::Printf(TEXT("TIMEOUT|owner|server %.1f, owner %.1f at the end, nearest %.1f; corrections:%s"), ServerX, OwnerPawn->GetActorLocation().X, Nearest, *Describe(OwnerProbe)));

			TestTrue(FString::Printf(TEXT("the server pawn never moved (%.1f -> %.1f)"), ServerX, ServerPawn->GetActorLocation().X), FMath::IsNearlyEqual(ServerPawn->GetActorLocation().X, ServerX, 0.5));
			TestTrue(FString::Printf(TEXT("the owner's pawn was corrected by the misprediction timeout:%s"), *Describe(OwnerProbe)), NumTimeoutCorrections(OwnerProbe, OwnerPawn.Get()) > 0);
			/** A landing resims the frames from the newest capture the server is known past, and the held stick drives the pawn again over them. */
			const double Allowed = NearestAllowed(DriftPerFrame, Resimulated);
			TestTrue(FString::Printf(TEXT("the owner's pawn came back to within %.1f cm of the server pawn at least once (nearest %.2f cm; %.1f cm per frame over the frames the landing resimulated, plus 12)"), Allowed, Nearest, DriftPerFrame), Nearest < Allowed);
		});

		auto RunOwnerSilent = [this, Mode](bool bInputToProxies, bool bTickOffsetSync)
		{
			if (!SetUpWorlds(Mode, /*bResimOnRemoteMispredict*/ true))
			{
				return;
			}
			if (!bInputToProxies)
			{
				Fixture.CVars.SetInt(TEXT("cadence.Input.ReplicateToSimProxies"), 0);
			}
			/** No tick offset sync and so no dilation ack either: the progress publication has its own interval and dates the silence alone. */
			if (!bTickOffsetSync)
			{
				Fixture.CVars.SetInt(TEXT("cadence.TickOffset.UpdateIntervalTime"), 0);
			}
			/** The observer's pawn never moves, so no state dates the silence: the server's own frames, heard through its manager's progress, the input heartbeat and the tick offset ack, have to. The owner drives once for its baseline, then stops. */
			OwnerStick = FVector2D(1.0, 0.0);
			Run(30);
			OwnerStick = FVector2D::ZeroVector;
			Run(45);
			const double ServerX = ServerPawn->GetActorLocation().X;
			const FVector ObserverStart = ServerObserverPawn->GetActorLocation();
			const UCadenceSubsystem* ClientDriver = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
			OwnerProbe.Reset();
			ServerPawn->Params.bServerIgnoresInput = true;
			OwnerStick = FVector2D(1.0, 0.0);
			const uint64 DriveStartFrame = ClientDriver ? ClientDriver->GetCadenceFrameNumber() : 0;
			bool bMoved = false;
			for (int32 Frame = 0; Frame < 60 && !bMoved; ++Frame)
			{
				Run(1);
				bMoved = OwnerPawn->GetActorLocation().X - ServerX > 30.0;
			}
			if (!TestTrue(FString::Printf(TEXT("the owner's pawn moved on the stick the server ignores (server %.1f, owner %.1f, stick %.2f)"), ServerX, OwnerPawn->GetActorLocation().X, OwnerPawn->HeldInput.X), bMoved))
			{
				return;
			}
			const uint64 DriveFrames = ClientDriver ? FMath::Max<uint64>(ClientDriver->GetCadenceFrameNumber() - DriveStartFrame, 1) : 1;
			const double DriftPerFrame = (OwnerPawn->GetActorLocation().X - ServerX) / static_cast<double>(DriveFrames);
			/** Sampled once the drive is under way: the press itself can resim on the observer, and only the correction's resim counts. */
			const uint64 ResimFramesBefore = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			/** The nearest the pawn comes back, counted from the first misprediction-timeout correction on: the samples before it only drift away. */
			double Nearest = TNumericLimits<double>::Max();
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			for (int32 Frame = 0; Frame < 120; ++Frame)
			{
				Run(1);
				if (NumTimeoutCorrections(OwnerProbe, OwnerPawn.Get()) > 0)
				{
					if (CorrectionHead == TNumericLimits<uint64>::Max() && ClientDriver != nullptr)
					{
						CorrectionHead = ClientDriver->GetCadenceFrameNumber();
					}
					Nearest = FMath::Min(Nearest, FMath::Abs(OwnerPawn->GetActorLocation().X - ServerX));
				}
			}
			AddInfo(FString::Printf(TEXT("TIMEOUT|owner-silent|server %.1f, owner %.1f at the end, nearest %.1f; corrections:%s"), ServerX, OwnerPawn->GetActorLocation().X, Nearest, *Describe(OwnerProbe)));

			TestTrue(FString::Printf(TEXT("the server pawn never moved (%.1f -> %.1f)"), ServerX, ServerPawn->GetActorLocation().X), FMath::IsNearlyEqual(ServerPawn->GetActorLocation().X, ServerX, 0.5));
			TestTrue(FString::Printf(TEXT("the observer's pawn never moved (%.1f cm)"), FVector::Dist(ServerObserverPawn->GetActorLocation(), ObserverStart)), FVector::Dist(ServerObserverPawn->GetActorLocation(), ObserverStart) < 0.5);
			TestTrue(FString::Printf(TEXT("the owner's pawn was corrected by the misprediction timeout with no state arriving for anything:%s"), *Describe(OwnerProbe)), NumTimeoutCorrections(OwnerProbe, OwnerPawn.Get()) > 0);
			const uint64 Resimulated = ResimulatedWindow(CorrectionHead, FirstTimeoutLanding(OwnerProbe, OwnerPawn.Get()));
			const double Allowed = NearestAllowed(DriftPerFrame, Resimulated);
			TestTrue(FString::Printf(TEXT("the owner's pawn came back to within %.1f cm of the server pawn at least once (nearest %.2f cm; %.1f cm per frame over the frames the landing resimulated, plus 12)"), Allowed, Nearest, DriftPerFrame), Nearest < Allowed);
			/** The landing resims: the frames from the newest capture the server is known past to the head run again. */
			const uint64 ResimFrames = ClientDriver ? ClientDriver->GetDriverStats().TotalGTResimFrames : 0;
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction resimulated from the newest capture the server is known past (%llu frame(s) resimulated)"), static_cast<unsigned long long>(ResimFrames - ResimFramesBefore)), ResimFrames > ResimFramesBefore);
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction landed below the head it was judged at (%llu frame(s))"), static_cast<unsigned long long>(Resimulated)), Resimulated > 0);
			{
				/** The heard clock must trail the server, never lead it: a stamp mistaken for a step or a step not yet run would both show here. */
				const UCadenceSubsystem* ServerCadence = Fixture.ServerContext.World->GetSubsystem<UCadenceSubsystem>();
				const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
				uint64 ServerProgress = ServerCadence ? ServerCadence->GetCadenceFrameNumber() : 0;
				if (ServerCadence != nullptr && UCadenceSubsystem::IsVariableFrame(Fixture.ServerContext.World))
				{
					int64 Step = 0;
					double Fraction = 0.0;
					UCadenceSubsystem::DecodeStamp(static_cast<int64>(ServerCadence->GetPhysicsStateFrame()), Step, Fraction);
					ServerProgress = static_cast<uint64>(FMath::Max<int64>(Step, 0));
				}
				const uint64 Heard = ClientCadence ? ClientCadence->GetNewestServerFrameHeard() : TNumericLimits<uint64>::Max();
				TestTrue(FString::Printf(TEXT("the client's heard server frame (%llu) trails the server's progress (%llu) by less than 90 frames"), static_cast<unsigned long long>(Heard), static_cast<unsigned long long>(ServerProgress)), Heard != TNumericLimits<uint64>::Max() && Heard <= ServerProgress && Heard + 90 >= ServerProgress);
			}
		};
		It(*(TEXT("a change only the owner predicts is corrected while nothing else moves") + Suffix), [RunOwnerSilent]()
		{
			RunOwnerSilent(/*bInputToProxies*/ true, /*bTickOffsetSync*/ true);
		});
		It(*(TEXT("a change only the owner predicts is corrected while nothing else moves and no input reaches the proxies") + Suffix), [RunOwnerSilent]()
		{
			RunOwnerSilent(/*bInputToProxies*/ false, /*bTickOffsetSync*/ true);
		});
		It(*(TEXT("a change only the owner predicts is corrected while nothing else moves and the tick offset sync is off") + Suffix), [RunOwnerSilent]()
		{
			RunOwnerSilent(/*bInputToProxies*/ true, /*bTickOffsetSync*/ false);
		});
		It(*(TEXT("silence dated without predicts") + Suffix), [this, RunOwnerSilent]()
		{
			/** No <predicts> runtime carries the server's frame here, so the manager's replicated progress has to date the silence alone. */
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 0);
			Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 1);
			Fixture.CVars.SetInt(TEXT("cadence.Progress.PublishIntervalTime"), 100);
			/** A build without the Verse cvars has no <predicts> runtime either, which is the same premise. */
			const IConsoleVariable* PredictsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"));
			if (PredictsEnabled != nullptr && !TestEqual(TEXT("Verse.Predicts.Enabled as the test set it"), PredictsEnabled->GetInt(), 0))
			{
				return;
			}
			const IConsoleVariable* SendEmptyPayloads = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.SendEmptyPayloads"));
			if (SendEmptyPayloads != nullptr && !TestEqual(TEXT("Verse.Predicts.SendEmptyPayloads as the test set it"), SendEmptyPayloads->GetInt(), 1))
			{
				return;
			}
			const IConsoleVariable* PublishInterval = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.Progress.PublishIntervalTime"));
			CADENCE_TEST_NOT_NULL(TEXT("cadence.Progress.PublishIntervalTime exists"), PublishInterval);
			if (!TestEqual(TEXT("cadence.Progress.PublishIntervalTime as the test set it"), PublishInterval->GetInt(), 100))
			{
				return;
			}
			RunOwnerSilent(/*bInputToProxies*/ false, /*bTickOffsetSync*/ false);
			/** The fixture applies cvars of its own after the read-backs above. */
			TestTrue(TEXT("Verse.Predicts.Enabled and Verse.Predicts.SendEmptyPayloads stayed as the test set them through the run"),
				(PredictsEnabled == nullptr || PredictsEnabled->GetInt() == 0) && (SendEmptyPayloads == nullptr || SendEmptyPayloads->GetInt() == 1));
			TestEqual(TEXT("cadence.Progress.PublishIntervalTime at the end of the run"), PublishInterval->GetInt(), 100);
		});

		It(*(TEXT("a proxy driven by input the server ignores is corrected while nothing else moves") + Suffix), [this, Mode]()
		{
			if (!SetUpWorlds(Mode, /*bResimOnRemoteMispredict*/ true))
			{
				return;
			}
			/** The observer predicts the owner's pawn from the fanned-out input the server applies but the pawn ignores, so the proxy drifts from a server pawn that never moves and never sends; nothing else moves either. */
			OwnerStick = FVector2D(1.0, 0.0);
			Run(30);
			OwnerStick = FVector2D::ZeroVector;
			Run(45);
			const double ServerX = ServerPawn->GetActorLocation().X;
			const UCadenceSubsystem* ObserverDriver = Fixture.ObserverContext.World->GetSubsystem<UCadenceSubsystem>();
			ObserverProbe.Reset();
			ServerPawn->Params.bServerIgnoresInput = true;
			OwnerStick = FVector2D(1.0, 0.0);
			const uint64 DriveStartFrame = ObserverDriver ? ObserverDriver->GetCadenceFrameNumber() : 0;
			bool bMoved = false;
			for (int32 Frame = 0; Frame < 90 && !bMoved; ++Frame)
			{
				Run(1);
				bMoved = ProxyPawn->GetActorLocation().X - ServerX > 30.0;
			}
			if (!TestTrue(FString::Printf(TEXT("the proxy moved on the owner's stick the server ignores (server %.1f, proxy %.1f)"), ServerX, ProxyPawn->GetActorLocation().X), bMoved))
			{
				return;
			}
			const uint64 DriveFrames = ObserverDriver ? FMath::Max<uint64>(ObserverDriver->GetCadenceFrameNumber() - DriveStartFrame, 1) : 1;
			const double DriftPerFrame = (ProxyPawn->GetActorLocation().X - ServerX) / static_cast<double>(DriveFrames);
			/** Sampled once the drive is under way: the press resims on the observer under ResimOnRemoteMispredict, and only the correction's resim counts. */
			const uint64 ResimFramesBefore = ObserverDriver ? ObserverDriver->GetDriverStats().TotalGTResimFrames : 0;
			/** The nearest the proxy comes back, counted from the first misprediction-timeout correction on: the samples before it only drift away. */
			double Nearest = TNumericLimits<double>::Max();
			uint64 CorrectionHead = TNumericLimits<uint64>::Max();
			for (int32 Frame = 0; Frame < 120; ++Frame)
			{
				Run(1);
				if (NumTimeoutCorrections(ObserverProbe, ProxyPawn.Get()) > 0)
				{
					if (CorrectionHead == TNumericLimits<uint64>::Max() && ObserverDriver != nullptr)
					{
						CorrectionHead = ObserverDriver->GetCadenceFrameNumber();
					}
					Nearest = FMath::Min(Nearest, FMath::Abs(ProxyPawn->GetActorLocation().X - ServerX));
				}
			}
			AddInfo(FString::Printf(TEXT("TIMEOUT|proxy-silent|server %.1f, proxy %.1f at the end, nearest %.1f; corrections:%s"), ServerX, ProxyPawn->GetActorLocation().X, Nearest, *Describe(ObserverProbe)));

			TestTrue(FString::Printf(TEXT("the server pawn never moved (%.1f -> %.1f)"), ServerX, ServerPawn->GetActorLocation().X), FMath::IsNearlyEqual(ServerPawn->GetActorLocation().X, ServerX, 0.5));
			TestTrue(FString::Printf(TEXT("the proxy was corrected by the misprediction timeout with no state arriving for anything:%s"), *Describe(ObserverProbe)), NumTimeoutCorrections(ObserverProbe, ProxyPawn.Get()) > 0);
			const uint64 Resimulated = ResimulatedWindow(CorrectionHead, FirstTimeoutLanding(ObserverProbe, ProxyPawn.Get()));
			const double Allowed = NearestAllowed(DriftPerFrame, Resimulated);
			TestTrue(FString::Printf(TEXT("the proxy came back to within %.1f cm of the server pawn at least once (nearest %.2f cm; %.1f cm per frame over the frames the landing resimulated, plus 12)"), Allowed, Nearest, DriftPerFrame), Nearest < Allowed);
			const uint64 ResimFrames = ObserverDriver ? ObserverDriver->GetDriverStats().TotalGTResimFrames : 0;
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction resimulated from the newest capture the server is known past (%llu frame(s) resimulated)"), static_cast<unsigned long long>(ResimFrames - ResimFramesBefore)), ResimFrames > ResimFramesBefore);
			TestTrue(FString::Printf(TEXT("the misprediction-timeout correction landed below the head it was judged at (%llu frame(s))"), static_cast<unsigned long long>(Resimulated)), Resimulated > 0);
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
