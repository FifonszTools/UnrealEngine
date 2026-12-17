// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Where a client's predicted objects stand against the server's, instant for instant, when a variable-frame resim takes each server state at its own instant
// (the FromClientState alignment), for predicted code written the ways an alignment step of the server's objects alone cannot serve.

#include "CadenceProxyMeasures.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceSubsystem.h"
#include "CadencePlayerInput.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::AlignmentFromClientStateSpec
{
	/** The pawn and its two links. */
	static constexpr int32 NumObjects = 1 + FCadenceTestPawnParams::NumLinks;

	/** The phases of every scenario, in order, and the frames each runs; the stick is held from the press to the release. */
	static const TCHAR* const PhaseNames[] = { TEXT("idle"), TEXT("press"), TEXT("steady"), TEXT("release"), TEXT("tail") };
	static constexpr int32 PhaseFrames[] = { 30, 30, 90, 30, 45 };
	static constexpr int32 NumPhases = UE_ARRAY_COUNT(PhaseFrames);
	static constexpr int32 SteadyPhase = 2;
	/** Frames before the first phase, unmeasured: the links start apart on the two sides and the first server states bring them together. */
	static constexpr int32 WarmUpFrames = 90;
	/** Frames after the last phase, unmeasured: the server reaches the instants the client's last samples were shown at. */
	static constexpr int32 SettleFrames = 30;

	/** How a run judges the server states it receives. */
	struct FFlow
	{
		const TCHAR* Name = TEXT("");
		/** With cadence.Resim.SkipWithinCm 0 no judge speaks: every received state the landing found different resims. */
		bool bNoJudge = false;
	};

	static const FFlow FromClientStateFlow{ TEXT("FromClientState") };
	static const FFlow FromClientStateNoJudgeFlow{ TEXT("FromClientStateNoJudge"), true };

	/** One way of writing predicted code, and what a run is held to on it. */
	struct FScenario
	{
		const TCHAR* Name = TEXT("");
		const TCHAR* What = TEXT("");
		FCadenceTestPawnParams Params;
		TArray<FFrameTimes::EMode, TInlineAllocator<4>> Modes;
		/** Further frame times a matrix run measures and does not judge: a slow client and one that hitches. */
		TArray<FFrameTimes::EMode, TInlineAllocator<3>> MatrixModes;
		/** The FromClientState alignment's ceiling, cm: the furthest any object may be shown from where the server has it at that instant, over the run. */
		double FromClientStateCeilingCm = 99.0;
		/** The last phase a run is judged on; the later ones are reported. */
		int32 LastComparedPhase = NumPhases - 1;
		/** Whether the run with no judge is held to the ceiling: not where the handler keeps input no capture holds, which a resim across the press cannot put back. */
		bool bCompareForcedResims = true;
		/** Frames each side holds its packets back: with 0 a server state reaches the client in the newest capture it has. */
		uint32 LagFrames = 3;
	};

	static TArray<FScenario> MakeScenarios()
	{
		using EMode = FFrameTimes::EMode;
		TArray<FScenario> Scenarios;
		{
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("StickHeldInState");
			Scenario.What = TEXT("a stick cached in the predicted state");
			Scenario.Modes = { EMode::VariableIndependent, EMode::Fixed, EMode::ServerAtStep };
			Scenario.FromClientStateCeilingCm = 0.3;
		}
		{
			/** A stick the handler caches outside any captured state: what a resim leaves in it is what the next frame runs on. */
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("StickHeldOutsideState");
			Scenario.What = TEXT("a stick cached outside the predicted state");
			Scenario.Params.Stick = ECadenceTestPawnStick::HeldOutsideState;
			Scenario.bCompareForcedResims = false;
			Scenario.Modes = { EMode::VariableIndependent, EMode::ServerAtStep };
			Scenario.FromClientStateCeilingCm = 0.3;
		}
		{
			/** A stick the tick zeroes needs an input event before every tick. The server raises a held level when a step's entry is due, not every frame: these run with the server at the physics rate, and are judged up to the release, where a server frame with no entry due moves nothing. */
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("StickZeroedInState");
			Scenario.What = TEXT("a stick cached in the predicted state and zeroed by every tick");
			Scenario.Params.Stick = ECadenceTestPawnStick::ZeroedInState;
			Scenario.Modes = { EMode::ServerAtStep };
			Scenario.FromClientStateCeilingCm = 0.3;
			Scenario.LastComparedPhase = SteadyPhase;
		}
		{
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("StickZeroedOutsideState");
			Scenario.What = TEXT("a stick no predicted state caches, consumed by the tick it is raised in");
			Scenario.Params.Stick = ECadenceTestPawnStick::ZeroedOutsideState;
			Scenario.Modes = { EMode::ServerAtStep };
			Scenario.FromClientStateCeilingCm = 0.3;
			Scenario.LastComparedPhase = SteadyPhase;
		}
		{
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("Chain");
			Scenario.What = TEXT("a pawn whose tick moves itself and a link, whose tick moves itself and a second link, their states arriving in different frames");
			Scenario.Params.bChain = true;
			Scenario.Params.PushEveryFrames = 2;
			Scenario.Params.LinkPushEveryFrames[1] = 3;
			Scenario.Params.LinkPushPhase[1] = 1;
			Scenario.Modes = { EMode::VariableIndependent, EMode::Fixed, EMode::ServerAtStep, EMode::VariableFast };
			Scenario.MatrixModes = { EMode::VariableSlow, EMode::HitchClient, EMode::ConstantSlow };
			Scenario.FromClientStateCeilingCm = 1.0;
		}
		{
			/** The chain with no latency added: the server's states land in the newest captures the client has. */
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("ChainNoLag");
			Scenario.What = TEXT("the chain with its states arriving in the newest capture");
			Scenario.Params.bChain = true;
			Scenario.Params.PushEveryFrames = 2;
			Scenario.Params.LinkPushEveryFrames[1] = 3;
			Scenario.Params.LinkPushPhase[1] = 1;
			Scenario.Modes = { EMode::VariableIndependent, EMode::ServerAtStep };
			Scenario.FromClientStateCeilingCm = 1.0;
			Scenario.LagFrames = 0;
		}
		{
			FScenario& Scenario = Scenarios.AddDefaulted_GetRef();
			Scenario.Name = TEXT("Manager");
			Scenario.What = TEXT("a pawn that stays put while its tick moves a link, whose tick moves itself and a second link");
			Scenario.Params.bChain = true;
			Scenario.Params.bMovesSelf = false;
			Scenario.Params.bPushOnlyWhileMoving = true;
			Scenario.Modes = { EMode::VariableIndependent, EMode::Fixed, EMode::ServerAtStep, EMode::VariableFast };
			Scenario.MatrixModes = { EMode::VariableSlow, EMode::HitchClient };
			Scenario.FromClientStateCeilingCm = 1.0;
		}
		return Scenarios;
	}

	/** What one run of a scenario under a flow measured. */
	struct FResult
	{
		/** Per phase and object: the furthest the client showed the object from where the server had it at the same instant, cm. */
		double MaxErrorCm[NumPhases][NumObjects] = {};
		double MaxHeadCm[NumPhases] = {};
		int32 NumResims[NumPhases] = {};
		int32 NumSkipped[NumPhases] = {};
		int32 NumResimulatedFrames[NumPhases] = {};
		/** Where the object the stick moves stood along X on each side as the phase ended, each at its own instant. */
		double ServerEndX[NumPhases] = {};
		double ClientEndX[NumPhases] = {};
		/** Per object: how far the stick took it along X on the server, from the end of the idle phase to the end of the steady one, cm. */
		double ServerTravelCm[NumObjects] = {};
		/** Per phase: the fewest instants any object was compared at. */
		int32 FewestCompared[NumPhases] = {};
		/** Over the whole run: resims that rewound nothing and dropped their corrections, and corrections taken at the live slot with nothing to replay. */
		uint64 NumAborted = 0;
		uint64 NumHeadResims = 0;
		/** Over the whole run: FromClientState drives whose state was received in the live slot, and FromClientState resims that started at the landing capture for want of one before it. */
		uint64 NumLiveSlotDrives = 0;
		uint64 NumWithoutCaptureBefore = 0;

		/** The largest error of any object over the phases up to LastPhase. */
		double WorstErrorCm(int32 LastPhase) const
		{
			double Worst = 0.0;
			for (int32 Phase = 0; Phase <= LastPhase && Phase < NumPhases; ++Phase)
			{
				for (int32 Object = 0; Object < NumObjects; ++Object)
				{
					Worst = FMath::Max(Worst, MaxErrorCm[Phase][Object]);
				}
			}
			return Worst;
		}

		/** Whether every object was compared at the server's instant of at least half the frames of each phase up to LastPhase: fewer would not stand for the phase. */
		bool ComparedMostOfEachPhase(int32 LastPhase) const
		{
			for (int32 Phase = 0; Phase <= LastPhase && Phase < NumPhases; ++Phase)
			{
				if (FewestCompared[Phase] * 2 < PhaseFrames[Phase])
				{
					return false;
				}
			}
			return true;
		}
	};
}

/** Predicted code written the ways an alignment step of the server's objects alone cannot serve, run on a real server and client. */
BEGIN_DEFINE_SPEC(FCadenceAlignmentFromClientStateSpec, "Cadence.Tests.VariableFrame.Alignment.FromClientState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::Proxy::FProbe Probe;
	TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
	TWeakObjectPtr<ACadenceTestPawn> ClientPawn;
	UEnhancedInputLocalPlayerSubsystem* ClientInput = nullptr;
	/** The stick the client injects before every one of its frames; zero injects nothing. */
	FVector2D Stick = FVector2D::ZeroVector;
	/** Whether the client holds the pawn's button down in the frames it holds the stick. */
	bool bButtonWithStick = false;
	/** The phase the samples taken now belong to; INDEX_NONE outside the measured phases. */
	int32 SampledPhase = INDEX_NONE;
	/** Each object's position against the physics clock, on the server and as the client showed it. */
	UE::Cadence::Tests::Proxy::FInstantTrace ServerTraces[UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::NumObjects];
	UE::Cadence::Tests::Proxy::FInstantTrace ClientTraces[UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::NumObjects];

	bool SetUpRun(const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FScenario& Scenario, const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FFlow& Flow, UE::Cadence::Tests::FFrameTimes::EMode Mode);
	void TearDownRun();
	void InjectStick();
	/** Adds each object's position on one side, at the instant that side's physics clock stands at, to its trace. */
	void Sample(const UWorld* World, const ACadenceTestPawn* Pawn, UE::Cadence::Tests::Proxy::FInstantTrace* Traces);
	/** Runs NumFrames server frames, the client's inside them, injecting Stick before each client frame and sampling both sides after each of their frames. */
	void RunFrames(int32 NumFrames);
	static FVector ObjectLocation(const ACadenceTestPawn& Pawn, int32 Object);
	/** Runs Scenario under Flow from set-up to tear-down, logging one row per phase; false, with an error, when the worlds could not be made. */
	bool RunScenario(const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FScenario& Scenario, const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FFlow& Flow, UE::Cadence::Tests::FFrameTimes::EMode Mode,
		UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FResult& OutResult);
END_DEFINE_SPEC(FCadenceAlignmentFromClientStateSpec)

bool FCadenceAlignmentFromClientStateSpec::SetUpRun(const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FScenario& Scenario, const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FFlow& Flow, UE::Cadence::Tests::FFrameTimes::EMode Mode)
{
	using namespace UE::Cadence::Tests;

	ACadenceTestPawn::NextParams = Scenario.Params;
	Stick = FVector2D::ZeroVector;
	bButtonWithStick = false;
	SampledPhase = INDEX_NONE;
	for (int32 Object = 0; Object < Private::AlignmentFromClientStateSpec::NumObjects; ++Object)
	{
		ServerTraces[Object].Samples.Reset();
		ClientTraces[Object].Samples.Reset();
	}

	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	Fixture.LagFrames = Scenario.LagFrames;
	/** The worlds engage under independent frame times; the scenario's own start once the pawns are in. */
	Fixture.FrameTimes.Reset(FFrameTimes::EMode::VariableIndependent);
	FFixtureOptions Options;
	Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	/** After SetUp, so the flow decides and not a fixture pass (CADENCE_TEST_CVARS). */
	if (Flow.bNoJudge)
	{
		Fixture.CVars.SetInt(TEXT("cadence.Resim.SkipWithinCm"), 0);
	}

	UWorld* ServerWorld = Fixture.ServerContext.World;
	UWorld* ClientWorld = Fixture.ClientContext.World;
	const bool bEngaged = Fixture.TickUntil([ServerWorld, ClientWorld]()
	{
		return UCadenceSubsystem::GetActiveFor(ServerWorld) != nullptr && UCadenceSubsystem::GetActiveFor(ClientWorld) != nullptr;
	}, 300);
	const bool bPawns = bEngaged && Fixture.TickUntil([this]()
	{
		const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
		ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
		ACadenceTestPawn* Client = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
		ServerPawn = Server;
		ClientPawn = Client;
		return Server != nullptr && Client != nullptr && Server->IsEnrolled() && Client->IsEnrolled();
	}, 300);
	if (!bPawns)
	{
		AddError(TEXT("Cadence didn't engage, or the pawns didn't enrol, within 300 ticks"));
		return false;
	}
	ClientInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(ClientWorld->GetFirstLocalPlayerFromController());
	if (ClientInput == nullptr)
	{
		AddError(TEXT("The client has no Enhanced Input subsystem to inject into"));
		return false;
	}
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ServerWorld);
	Fixture.FrameTimes.Reset(Mode);
	Fixture.FrameTimes.ServerStepSeconds = (StepSeconds > 0.0) ? static_cast<float>(StepSeconds) : Fixture.FrameTimes.ServerStepSeconds;
	/** A mode that runs several client frames in one server frame: each gets the stick, and is sampled as it ends. */
	Fixture.BeforeFastClientFrame = [this]()
	{
		Sample(Fixture.ClientContext.World, ClientPawn.Get(), ClientTraces);
		InjectStick();
	};
	Probe.Start(ClientWorld);
	/** CADENCE_FROMCLIENTSTATE_DIAG in the environment: every input event and tick of both pawns from the steady phase on, one line each. */
	if (!FPlatformMisc::GetEnvironmentVariable(TEXT("CADENCE_FROMCLIENTSTATE_DIAG")).IsEmpty())
	{
		for (ACadenceTestPawn* Pawn : { ServerPawn.Get(), ClientPawn.Get() })
		{
			Pawn->Trace = [this](const ACadenceTestPawn& Traced, const TCHAR* What, float DeltaTime)
			{
				const UWorld* World = Traced.GetWorld();
				const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
				if (SampledPhase < UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::SteadyPhase || Cadence == nullptr)
				{
					return;
				}
				AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEDIAG|%s|phase=%d|%s|lf=%llu|resim=%d|instant=%.3f|dt=%.4f|stick=%.2f|x=%.2f"), Traced.HasAuthority() ? TEXT("server") : TEXT("client"), SampledPhase, What,
					static_cast<unsigned long long>(Cadence->GetCadenceFrameNumber()), UCadenceSubsystem::IsResimulatingFrame(World) ? 1 : 0,
					UE::Cadence::Tests::Proxy::FInstantTrace::StampToSteps(Cadence->GetPhysicsStateFrame()), DeltaTime, Traced.HeldInput.X, Traced.GetActorLocation().X));
			};
		}
	}
	return true;
}

void FCadenceAlignmentFromClientStateSpec::TearDownRun()
{
	Probe.Stop();
	ClientInput = nullptr;
	ServerPawn.Reset();
	ClientPawn.Reset();
	Fixture.TearDown();
	Fixture.FrameTimes = UE::Cadence::Tests::FFrameTimes();
	ACadenceTestPawn::NextParams = FCadenceTestPawnParams();
}

void FCadenceAlignmentFromClientStateSpec::InjectStick()
{
	if (ClientInput != nullptr && !Stick.IsNearlyZero())
	{
		ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		if (bButtonWithStick)
		{
			ClientInput->InjectInputForAction(ACadenceTestPawn::GetButtonAction(), FInputActionValue(true), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
		}
	}
}

FVector FCadenceAlignmentFromClientStateSpec::ObjectLocation(const ACadenceTestPawn& Pawn, int32 Object)
{
	const UCadenceTestLink* Link = (Object > 0) ? Pawn.GetLink(Object - 1) : nullptr;
	return (Link != nullptr) ? Link->Location : Pawn.GetActorLocation();
}

void FCadenceAlignmentFromClientStateSpec::Sample(const UWorld* World, const ACadenceTestPawn* Pawn, UE::Cadence::Tests::Proxy::FInstantTrace* Traces)
{
	using namespace UE::Cadence::Tests;

	const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(World);
	if (Cadence == nullptr || Pawn == nullptr)
	{
		return;
	}
	const double Instant = Proxy::FInstantTrace::StampToSteps(Cadence->GetPhysicsStateFrame());
	for (int32 Object = 0; Object < Private::AlignmentFromClientStateSpec::NumObjects; ++Object)
	{
		Traces[Object].Add(Instant, ObjectLocation(*Pawn, Object), SampledPhase);
	}
}

void FCadenceAlignmentFromClientStateSpec::RunFrames(int32 NumFrames)
{
	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		InjectStick();
		Fixture.Tick(1);
		Sample(Fixture.ServerContext.World, ServerPawn.Get(), ServerTraces);
		Sample(Fixture.ClientContext.World, ClientPawn.Get(), ClientTraces);
	}
}

bool FCadenceAlignmentFromClientStateSpec::RunScenario(const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FScenario& Scenario, const UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FFlow& Flow, UE::Cadence::Tests::FFrameTimes::EMode Mode,
	UE::Cadence::Tests::Private::AlignmentFromClientStateSpec::FResult& OutResult)
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateSpec;

	OutResult = FResult();
	ON_SCOPE_EXIT{ TearDownRun(); };
	if (!SetUpRun(Scenario, Flow, Mode))
	{
		return false;
	}
	RunFrames(WarmUpFrames);
	const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
	const UCadenceSubsystem::FCadenceDriverStats StatsBefore = (ClientCadence != nullptr) ? ClientCadence->GetDriverStats() : UCadenceSubsystem::FCadenceDriverStats();
	double ServerIdleEndX[NumObjects] = {};
	for (int32 Phase = 0; Phase < NumPhases; ++Phase)
	{
		Stick = (Phase == 1 || Phase == 2) ? FVector2D(1.0, 0.0) : FVector2D::ZeroVector;
		SampledPhase = Phase;
		Probe.Reset();
		RunFrames(PhaseFrames[Phase]);
		for (int32 Object = 0; Object < NumObjects && ServerPawn.IsValid(); ++Object)
		{
			const double X = ObjectLocation(*ServerPawn, Object).X;
			ServerIdleEndX[Object] = (Phase == 0) ? X : ServerIdleEndX[Object];
			OutResult.ServerTravelCm[Object] = (Phase == SteadyPhase) ? FMath::Abs(X - ServerIdleEndX[Object]) : OutResult.ServerTravelCm[Object];
		}
		/** The object the stick moves: the pawn, or link 0 for a pawn that stays put. */
		const int32 Moved = Scenario.Params.bMovesSelf ? 0 : 1;
		OutResult.ServerEndX[Phase] = ServerPawn.IsValid() ? ObjectLocation(*ServerPawn, Moved).X : 0.0;
		OutResult.ClientEndX[Phase] = ClientPawn.IsValid() ? ObjectLocation(*ClientPawn, Moved).X : 0.0;
		OutResult.MaxHeadCm[Phase] = Probe.MaxHead();
		OutResult.NumResims[Phase] = Probe.Resims.Num();
		OutResult.NumSkipped[Phase] = Probe.NumSkipped();
		OutResult.NumResimulatedFrames[Phase] = Probe.NumResimulatedFrames();
	}
	SampledPhase = INDEX_NONE;
	RunFrames(SettleFrames);
	if (ClientCadence != nullptr)
	{
		OutResult.NumAborted = ClientCadence->GetDriverStats().TotalAbortedGameThreadResims - StatsBefore.TotalAbortedGameThreadResims;
		OutResult.NumHeadResims = ClientCadence->GetDriverStats().TotalHeadGameThreadResims - StatsBefore.TotalHeadGameThreadResims;
		OutResult.NumLiveSlotDrives = ClientCadence->GetDriverStats().TotalFromClientStateLiveSlotDrives - StatsBefore.TotalFromClientStateLiveSlotDrives;
		OutResult.NumWithoutCaptureBefore = ClientCadence->GetDriverStats().TotalFromClientStateResimsWithoutCaptureBefore - StatsBefore.TotalFromClientStateResimsWithoutCaptureBefore;
	}
	AddInfo(FString::Printf(TEXT("FROMCLIENTSTATERUN|scenario=%s|flow=%s|mode=%s|aborted=%llu|headResims=%llu|liveSlotDrives=%llu|noCaptureBefore=%llu"), Scenario.Name, Flow.Name, FFrameTimes::Name(Mode),
		static_cast<unsigned long long>(OutResult.NumAborted), static_cast<unsigned long long>(OutResult.NumHeadResims), static_cast<unsigned long long>(OutResult.NumLiveSlotDrives),
		static_cast<unsigned long long>(OutResult.NumWithoutCaptureBefore)));

	for (int32 Phase = 0; Phase < NumPhases; ++Phase)
	{
		/** For each instant the server sampled in the phase: where the client showed the object at that instant, between its own frames' samples. */
		for (int32 Object = 0; Object < NumObjects; ++Object)
		{
			const Proxy::FLeadStats Lead = Proxy::ComputeLead(ClientTraces[Object], ServerTraces[Object], Phase);
			OutResult.MaxErrorCm[Phase][Object] = Lead.Max;
			OutResult.FewestCompared[Phase] = (Object == 0) ? Lead.Num : FMath::Min(OutResult.FewestCompared[Phase], Lead.Num);
		}
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATE|scenario=%s|flow=%s|mode=%s|phase=%s|frames=%d|resims=%d|skipped=%d|replayed=%d|maxHead=%.3f|errPawn=%.3f|errLink0=%.3f|errLink1=%.3f|serverX=%.1f|clientX=%.1f"),
			Scenario.Name, Flow.Name, FFrameTimes::Name(Mode), PhaseNames[Phase], PhaseFrames[Phase], OutResult.NumResims[Phase], OutResult.NumSkipped[Phase], OutResult.NumResimulatedFrames[Phase],
			OutResult.MaxHeadCm[Phase], OutResult.MaxErrorCm[Phase][0], OutResult.MaxErrorCm[Phase][1], OutResult.MaxErrorCm[Phase][2], OutResult.ServerEndX[Phase], OutResult.ClientEndX[Phase]));
	}
	return true;
}

void FCadenceAlignmentFromClientStateSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Private::AlignmentFromClientStateSpec;

	AfterEach([this]()
	{
		TearDownRun();
	});

	It(TEXT("a later part of a step run in parts does not raise again a stick raised for one frame"), [this]()
	{
		/** A stick raised for single frames, as an action with a one-shot trigger raises it: such a frame records a press and a level, and neither frame beside it holds the level. */
		constexpr int32 CountedFrames = 120;
		constexpr int32 FramesPerPulse = 4;
		constexpr int32 FramesAfterPulses = 20;
		const TArray<FScenario> Scenarios = MakeScenarios();
		const FScenario* Chain = Scenarios.FindByPredicate([](const FScenario& Scenario) { return FCString::Strcmp(Scenario.Name, TEXT("Chain")) == 0; });
		ON_SCOPE_EXIT{ TearDownRun(); };
		/** With no judge every received state resims, so the frames run in parts throughout. */
		if (Chain == nullptr || !SetUpRun(*Chain, FromClientStateNoJudgeFlow, FFrameTimes::EMode::VariableIndependent))
		{
			return;
		}
		/** The stick goes in before a tick's first client frame alone, so a pulse is one frame long. */
		Fixture.BeforeFastClientFrame = [this]()
		{
			Sample(Fixture.ClientContext.World, ClientPawn.Get(), ClientTraces);
		};
		RunFrames(WarmUpFrames);
		const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
		const APlayerController* ClientController = Fixture.ClientContext.World->GetFirstPlayerController();
		const UCadencePlayerInput* PlayerInput = (ClientController != nullptr) ? Cast<UCadencePlayerInput>(ClientController->PlayerInput) : nullptr;
		if (ClientCadence == nullptr || !ClientPawn.IsValid() || PlayerInput == nullptr)
		{
			AddError(TEXT("The client lost Cadence, its pawn or its recording player input"));
			return;
		}
		/** Raises of the stick seen while a frame was resimulated; one at the frame its raise before it in the same resim was at is a later part's. */
		struct FRaises
		{
			int32 NumMoves = 0;
			int32 NumMovesInLaterParts = 0;
			int32 NumMovesInLaterPartsOfNewestFrame = 0;
			uint64 LastMoveFrame = TNumericLimits<uint64>::Max();
			/** Frames whose first part raised the stick and that ticked again in a later part: what the count above is taken over. */
			int32 NumPulseFramesInParts = 0;
			uint64 TickedFrame = TNumericLimits<uint64>::Max();
			int32 NumTicksInFrame = 0;
		};
		const TSharedRef<FRaises> Raises = MakeShared<FRaises>();
		ClientPawn->Trace = [Raises, PlayerInput](const ACadenceTestPawn& Traced, const TCHAR* What, float DeltaTime)
		{
			const UWorld* World = Traced.GetWorld();
			if (!UCadenceSubsystem::IsResimulatingFrame(World))
			{
				Raises->LastMoveFrame = TNumericLimits<uint64>::Max();
				Raises->TickedFrame = TNumericLimits<uint64>::Max();
				return;
			}
			const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(World);
			if (FCString::Strcmp(What, TEXT("Tick")) == 0)
			{
				Raises->NumTicksInFrame = (Frame == Raises->TickedFrame) ? Raises->NumTicksInFrame + 1 : 1;
				Raises->TickedFrame = Frame;
				Raises->NumPulseFramesInParts += (Raises->NumTicksInFrame == 2 && Frame == Raises->LastMoveFrame) ? 1 : 0;
				return;
			}
			if (FCString::Strcmp(What, TEXT("Move")) != 0)
			{
				return;
			}
			++Raises->NumMoves;
			if (Frame == Raises->LastMoveFrame)
			{
				/** Until the frame after is recorded a pulse cannot be told from the first frame of a hold, and is raised as one. */
				uint64 OldestFrame = 0;
				uint64 NewestFrame = 0;
				const bool bNextRecorded = PlayerInput->GetRecordedFrameRange(OldestFrame, NewestFrame) && Frame + 1 <= NewestFrame;
				Raises->NumMovesInLaterParts += bNextRecorded ? 1 : 0;
				Raises->NumMovesInLaterPartsOfNewestFrame += bNextRecorded ? 0 : 1;
			}
			Raises->LastMoveFrame = Frame;
		};
		const uint64 LaterPartsBefore = ClientCadence->GetDriverStats().TotalFromClientStateParts;
		for (int32 Frame = 0; Frame < CountedFrames; ++Frame)
		{
			Stick = (Frame % FramesPerPulse == 0) ? FVector2D(1.0, 0.0) : FVector2D::ZeroVector;
			RunFrames(1);
		}
		Stick = FVector2D::ZeroVector;
		RunFrames(FramesAfterPulses);
		const uint64 NumLaterParts = ClientCadence->GetDriverStats().TotalFromClientStateParts - LaterPartsBefore;
		if (ClientPawn.IsValid())
		{
			ClientPawn->Trace = nullptr;
		}
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEINPUT|pulses|laterParts=%llu|moves=%d|movesInLaterParts=%d|movesInLaterPartsOfNewestFrame=%d"), static_cast<unsigned long long>(NumLaterParts),
			Raises->NumMoves, Raises->NumMovesInLaterParts, Raises->NumMovesInLaterPartsOfNewestFrame));
		TestTrue(TEXT("Resims ran later parts of steps run in parts"), NumLaterParts > 0);
		TestTrue(TEXT("Resims raised the stick"), Raises->NumMoves > 0);
		TestTrue(FString::Printf(TEXT("Frames the stick was raised in were resimulated in more than one part (%d)"), Raises->NumPulseFramesInParts), Raises->NumPulseFramesInParts > 0);
		TestEqual(TEXT("Raises in later parts of a stick raised for one frame, in frames whose next frame is recorded"), Raises->NumMovesInLaterParts, 0);
	});

	It(TEXT("a later part of a step run in parts raises a held stick and a held button again"), [this]()
	{
		/** Frames the stick and the button are held before the count starts: more than a resim rewinds, so every resimulated frame is one both were held in. */
		constexpr int32 HeldFramesBeforeCount = 45;
		constexpr int32 CountedFrames = 60;
		const TArray<FScenario> Scenarios = MakeScenarios();
		const FScenario* Chain = Scenarios.FindByPredicate([](const FScenario& Scenario) { return FCString::Strcmp(Scenario.Name, TEXT("Chain")) == 0; });
		ON_SCOPE_EXIT{ TearDownRun(); };
		/** With no judge every received state resims, so the frames run in parts throughout. */
		if (Chain == nullptr || !SetUpRun(*Chain, FromClientStateNoJudgeFlow, FFrameTimes::EMode::VariableIndependent))
		{
			return;
		}
		RunFrames(WarmUpFrames);
		Stick = FVector2D(1.0, 0.0);
		bButtonWithStick = true;
		RunFrames(HeldFramesBeforeCount);
		const UCadenceSubsystem* ClientCadence = UCadenceSubsystem::GetActiveFor(Fixture.ClientContext.World);
		if (ClientCadence == nullptr || !ClientPawn.IsValid())
		{
			AddError(TEXT("The client lost Cadence or its pawn"));
			return;
		}
		/** Raises seen while a frame was resimulated; one at the frame the action's raise before it in the same resim was at is a later part's. */
		struct FRaises
		{
			int32 NumMoves = 0;
			int32 NumButtons = 0;
			int32 NumMovesInLaterParts = 0;
			int32 NumButtonsInLaterParts = 0;
			uint64 LastMoveFrame = TNumericLimits<uint64>::Max();
			uint64 LastButtonFrame = TNumericLimits<uint64>::Max();
			/** The stick is raised before the button in every part that raises both: the stick's last raise tells which part a button's is in. */
			bool bLastMoveInLaterPart = false;
		};
		const TSharedRef<FRaises> Raises = MakeShared<FRaises>();
		ClientPawn->Trace = [Raises](const ACadenceTestPawn& Traced, const TCHAR* What, float DeltaTime)
		{
			const UWorld* World = Traced.GetWorld();
			/** A forward frame's events and tick lie between two resims. */
			if (!UCadenceSubsystem::IsResimulatingFrame(World))
			{
				Raises->LastMoveFrame = TNumericLimits<uint64>::Max();
				Raises->LastButtonFrame = TNumericLimits<uint64>::Max();
				Raises->bLastMoveInLaterPart = false;
				return;
			}
			const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(World);
			if (FCString::Strcmp(What, TEXT("Move")) == 0)
			{
				++Raises->NumMoves;
				Raises->bLastMoveInLaterPart = Frame == Raises->LastMoveFrame;
				Raises->NumMovesInLaterParts += Raises->bLastMoveInLaterPart ? 1 : 0;
				Raises->LastMoveFrame = Frame;
			}
			else if (FCString::Strcmp(What, TEXT("Button")) == 0)
			{
				++Raises->NumButtons;
				Raises->NumButtonsInLaterParts += (Frame == Raises->LastButtonFrame || Raises->bLastMoveInLaterPart) ? 1 : 0;
				Raises->LastButtonFrame = Frame;
			}
		};
		const uint64 LaterPartsBefore = ClientCadence->GetDriverStats().TotalFromClientStateParts;
		RunFrames(CountedFrames);
		const uint64 NumLaterParts = ClientCadence->GetDriverStats().TotalFromClientStateParts - LaterPartsBefore;
		if (ClientPawn.IsValid())
		{
			ClientPawn->Trace = nullptr;
		}
		AddInfo(FString::Printf(TEXT("FROMCLIENTSTATEINPUT|laterParts=%llu|moves=%d|buttons=%d|movesInLaterParts=%d|buttonsInLaterParts=%d"), static_cast<unsigned long long>(NumLaterParts),
			Raises->NumMoves, Raises->NumButtons, Raises->NumMovesInLaterParts, Raises->NumButtonsInLaterParts));
		TestTrue(TEXT("Resims ran later parts of steps run in parts"), NumLaterParts > 0);
		TestTrue(TEXT("Resims raised the button"), Raises->NumButtons > 0);
		TestEqual(TEXT("Raises of the button in later parts, one per part"), static_cast<int64>(Raises->NumButtonsInLaterParts), static_cast<int64>(NumLaterParts));
		TestEqual(TEXT("Raises of the stick in later parts, one per part"), static_cast<int64>(Raises->NumMovesInLaterParts), static_cast<int64>(NumLaterParts));
		/** Every part raises both: each was held in the frames beside the one resimulated. */
		TestEqual(TEXT("Raises of the stick beyond the button's"), Raises->NumMoves - Raises->NumButtons, 0);
	});

	for (const FScenario& Scenario : MakeScenarios())
	{
		TArray<FFrameTimes::EMode, TInlineAllocator<6>> Modes(Scenario.Modes);
		if (Proxy::IsMatrixRun())
		{
			Modes.Append(Scenario.MatrixModes);
		}
		for (const FFrameTimes::EMode Mode : Modes)
		{
			It(FString::Printf(TEXT("%s stays on the server's path under the FromClientState alignment: %s (%s)"), Scenario.Name, Scenario.What, FFrameTimes::Name(Mode)), [this, Scenario, Mode]()
			{
				FResult FromClientState;
				if (!RunScenario(Scenario, FromClientStateFlow, Mode, FromClientState))
				{
					return;
				}
				/** A matrix run also measures the flow with no judge, and judges nothing. */
				if (Proxy::IsMatrixRun())
				{
					FResult Measured;
					RunScenario(Scenario, FromClientStateNoJudgeFlow, Mode, Measured);
					return;
				}
				/** With no judge every received state resims: the steps run in parts themselves are held to the ceiling, where the judged flow skips most of them. */
				FResult Forced;
				if (!RunScenario(Scenario, FromClientStateNoJudgeFlow, Mode, Forced))
				{
					return;
				}
				const double ForcedWorstCm = Forced.WorstErrorCm(Scenario.LastComparedPhase);
				TestTrue(TEXT("With no judge the FromClientState alignment resimulated frames in steady motion"), Forced.NumResimulatedFrames[SteadyPhase] > 0);
				TestEqual(TEXT("Resims the FromClientState alignment dropped with no judge"), Forced.NumAborted, static_cast<uint64>(0));
				TestTrue(FString::Printf(TEXT("With every state resimulated every object is shown within %.2f cm of the server's at each instant (%.3f)"), Scenario.FromClientStateCeilingCm, ForcedWorstCm),
					!Scenario.bCompareForcedResims || (ForcedWorstCm < Scenario.FromClientStateCeilingCm && Forced.ComparedMostOfEachPhase(Scenario.LastComparedPhase)));
				/** The objects the stick moves: the pawn unless it stays put, and with it both links of a chain. */
				for (int32 Object = Scenario.Params.bMovesSelf ? 0 : 1; Object < (Scenario.Params.bChain ? NumObjects : 1); ++Object)
				{
					TestTrue(FString::Printf(TEXT("The stick moved the server's object %d (%.1f cm)"), Object, FromClientState.ServerTravelCm[Object]), FromClientState.ServerTravelCm[Object] > 100.0);
				}
				TestTrue(TEXT("Every object was compared at the server's instants of most frames of each judged phase"), FromClientState.ComparedMostOfEachPhase(Scenario.LastComparedPhase));
				TestTrue(TEXT("The FromClientState alignment took server states in steady motion"), FromClientState.NumResims[SteadyPhase] > 0);
				TestEqual(TEXT("Resims the FromClientState alignment dropped"), FromClientState.NumAborted, static_cast<uint64>(0));
				const double FromClientStateWorstCm = FromClientState.WorstErrorCm(Scenario.LastComparedPhase);
				TestTrue(FString::Printf(TEXT("Under the FromClientState alignment every object is shown within %.2f cm of the server's at each instant (%.3f)"), Scenario.FromClientStateCeilingCm, FromClientStateWorstCm),
					FromClientStateWorstCm < Scenario.FromClientStateCeilingCm);
			});
		}
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
