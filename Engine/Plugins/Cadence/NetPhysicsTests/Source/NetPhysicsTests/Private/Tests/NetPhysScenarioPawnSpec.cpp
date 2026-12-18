// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysScenarioFrameRatio.h"
#include "NetPhysScenarioParity.h"
#include "NetPhysScenarioPawnStand.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Scenario.Pawn, the pawn alone on a floor: idle, a held direction, taps and reversals, a clamping server, hitches, and other step and frame rates. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnSpec, "Scenario.Pawn", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How the worlds of a hold-and-release scene tick. */
	struct FHoldVariant
	{
		/** Physics steps per second. */
		int32 StepRate = 30;
		/** Every client ticks TicksPerFrame times on every FramePeriod-th engine frame, each tick FramePeriod / TicksPerFrame of a step long. */
		int32 TicksPerFrame = 1;
		int32 FramePeriod = 1;
		/** Which clients step their physics slower than the server; none by default. */
		UE::NetPhysics::Tests::FrameRatioScenes::FMix Mix;
	};

	/** One stretch of a scripted input: the move along X the owner feeds for that many engine frames. */
	struct FInputStep
	{
		int32 NumFrames = 0;
		float MoveX = 0.0f;
	};

	void DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model);
	/** bRaisedLevels: the pawn replicates its velocity with two decimals and its rotation with short components too; its location is at two decimals as every pawn's is, which is enough for per-step quantization to take hold of it. */
	void RunIdle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bPerStepQuantization, bool bRaisedLevels);
	void RunHoldRelease(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, const FHoldVariant& Variant);
	/** bObserverHears false: the observer loses every packet while the script plays; the case then judges no ceilings. */
	void RunPulses(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bObserverHears);
	void RunClamped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model);
	void RunHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 HitchWorld);
	/** Feeds the owner each step of the script for its frames and reads the observer's input history after every frame. */
	void PlayInputSteps(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, UE::NetPhysics::Tests::PawnStand::FDrawnTrace& Trace, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, TConstArrayView<FInputStep> Steps, TMap<int32, FNetPhysPawnHistoryEntry>& InOutObserverInputs);
	/** Keeps the newest reading of every entry the input history of one world holds for the 30 server frames before the one it simulates next. */
	void PollInputHistory(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex, TMap<int32, FNetPhysPawnHistoryEntry>& InOutEntries);
	/** The resimulations of owner and observer since the counts in Before, logged and returned as owner plus observer. */
	int32 LogResims(const int32 Before[2]);

	static constexpr int32 NumHitchFrames = 10;
	/** The frames a hitch is given to be over: the engine's tick offset correction and time dilation work over a second or two. */
	static constexpr int32 NumRecoverFrames = 60;
	/** Half of the pawn's drive: 1000 cm/s^2 against 686 cm/s^2 of friction. */
	static constexpr double HoldInput = 0.5;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysScenarioPawnSpec)

void FNetPhysScenarioPawnSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		DefineCasesOfModel(Context, ENetPhysPawnModel::Legacy);
		DefineCasesOfModel(Context, ENetPhysPawnModel::Payload);
	});
}

void FNetPhysScenarioPawnSpec::DefineCasesOfModel(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	const FString IdleId = PawnStand::MakeCaseId(TEXT("SC-PWN-01"), Model);
	Case(PawnStand::MakeCaseName(IdleId, TEXT("Idle on the floor for 10 s"), Model), [this, Context, IdleId, Model]()
	{
		RunIdle(Context, IdleId, Model, /*bPerStepQuantization*/ false, /*bRaisedLevels*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString QuantizedIdleId = PawnStand::MakeCaseId(TEXT("SC-PWN-01b"), Model);
	Case(PawnStand::MakeCaseName(QuantizedIdleId, TEXT("Idle on the floor for 10 s with per-step quantization on"), Model), [this, Context, QuantizedIdleId, Model]()
	{
		RunIdle(Context, QuantizedIdleId, Model, /*bPerStepQuantization*/ true, /*bRaisedLevels*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString RaisedIdleId = PawnStand::MakeCaseId(TEXT("SC-PWN-01c"), Model);
	Case(PawnStand::MakeCaseName(RaisedIdleId, TEXT("Idle on the floor for 10 s with per-step quantization on and the pawn's velocity and rotation levels raised"), Model), [this, Context, RaisedIdleId, Model]()
	{
		RunIdle(Context, RaisedIdleId, Model, /*bPerStepQuantization*/ true, /*bRaisedLevels*/ true);
	}, ENetPhysHostCapability::Pawn);

	const FString HoldId = PawnStand::MakeCaseId(TEXT("SC-PWN-02"), Model);
	Case(PawnStand::MakeCaseName(HoldId, TEXT("Hold a direction 3 s and release"), Model), [this, Context, HoldId, Model]()
	{
		RunHoldRelease(Context, HoldId, Model, FHoldVariant());
	}, ENetPhysHostCapability::Pawn);

	/** SC-FRT-01: the same scene with clients that step their physics at half the server's rate. */
	for (int32 MixIndex = 0; MixIndex < FrameRatioScenes::NumMixes; ++MixIndex)
	{
		const FString MixId = PawnStand::MakeCaseId(*FString::Printf(TEXT("SC-FRT-01%s"), FrameRatioScenes::GetMix(MixIndex, TEXT("")).Suffix), Model);
		Case(PawnStand::MakeCaseName(MixId, *FString::Printf(TEXT("Hold a direction 3 s and release, %s"), FrameRatioScenes::GetMix(MixIndex, TEXT("")).Title), Model), [this, Context, HoldId, MixId, MixIndex, Model]()
		{
			FHoldVariant Variant;
			Variant.Mix = FrameRatioScenes::GetMix(MixIndex, *HoldId);
			RunHoldRelease(Context, MixId, Model, Variant);
		}, ENetPhysHostCapability::Pawn);
	}

	if (ScenarioParity::IsComparedDriver(Context))
	{
		const FString ParityId = PawnStand::MakeCaseId(TEXT("SC-PAR-01a"), Model);
		Case(PawnStand::MakeCaseName(ParityId, TEXT("Hold a direction 3 s and release gives the server trajectory it gives under Stock"), Model), [this, Context, HoldId, ParityId, Model]()
		{
			{
				/** The scene's own checks belong to the scene's case under each driver; here only the server's rows are compared. */
				FScopedUnjudgedChecks SceneNotJudged(*this);
				RunHoldRelease(ScenarioParity::MakeReferenceContext(Context), HoldId, Model, FHoldVariant());
			}
			const TArray<FNetPhysScenarioTrajectoryRow> Reference = ScenarioParity::ReadServerRows(Fixture);
			Fixture.TearDown();
			{
				FScopedUnjudgedChecks SceneNotJudged(*this);
				RunHoldRelease(Context, HoldId, Model, FHoldVariant());
			}
			const ScenarioParity::FParity Parity = ScenarioParity::CheckSameServerRows(*this, ParityId, Context.Driver, Reference, ScenarioParity::ReadServerRows(Fixture));
			LogValue(TEXT("ParityRowsCompared"), Parity.Best.NumRowsCompared);
			LogValue(TEXT("ParityFrameShift"), Parity.Best.FrameShift);
			LogValue(TEXT("ParityMaxDistanceCm"), Parity.Best.MaxDistanceCm);
			LogValue(TEXT("ParityMaxDistanceUnshiftedCm"), Parity.Unshifted.MaxDistanceCm);
		}, ENetPhysHostCapability::Pawn);
	}

	const FString PulsesId = PawnStand::MakeCaseId(TEXT("SC-PWN-03"), Model);
	Case(PawnStand::MakeCaseName(PulsesId, TEXT("Taps and pulses and direction reversals"), Model), [this, Context, PulsesId, Model]()
	{
		RunPulses(Context, PulsesId, Model, /*bObserverHears*/ true);
	}, ENetPhysHostCapability::Pawn);

	/** An observer that hears nothing while the script plays cannot have the edges. */
	Control(PulsesId, { *PawnStand::MakeId(PulsesId, TEXT("2")) }, [this, Context, PulsesId, Model]()
	{
		RunPulses(Context, PulsesId, Model, /*bObserverHears*/ false);
	}, ENetPhysHostCapability::Pawn);

	const FString ClampedId = PawnStand::MakeCaseId(TEXT("SC-PWN-06"), Model);
	Case(PawnStand::MakeCaseName(ClampedId, TEXT("Server clamps the input while the client sends more"), Model), [this, Context, ClampedId, Model]()
	{
		RunClamped(Context, ClampedId, Model);
	}, ENetPhysHostCapability::Pawn);

	const FString ClientHitchId = PawnStand::MakeCaseId(TEXT("SC-PWN-07a"), Model);
	Case(PawnStand::MakeCaseName(ClientHitchId, TEXT("Client hitch while a direction is held"), Model), [this, Context, ClientHitchId, Model]()
	{
		RunHitch(Context, ClientHitchId, Model, FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient));
	}, ENetPhysHostCapability::Pawn);

	const FString ClientHitchRestId = PawnStand::MakeCaseId(TEXT("SC-PWN-07a"), Model) + TEXT("r");
	if (RestRule::HasRestCaseOfItsOwn(ClientHitchId))
	{
		Case(PawnStand::MakeCaseName(ClientHitchRestId, TEXT("Client hitch while a direction is held, the pawn rests where the server has it"), Model), [this, Context, ClientHitchRestId, Model]()
		{
			RunHitch(Context, ClientHitchRestId, Model, FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient));
		}, ENetPhysHostCapability::Pawn);
	}

	const FString ServerHitchId = PawnStand::MakeCaseId(TEXT("SC-PWN-07b"), Model);
	Case(PawnStand::MakeCaseName(ServerHitchId, TEXT("Server hitch while a direction is held"), Model), [this, Context, ServerHitchId, Model]()
	{
		RunHitch(Context, ServerHitchId, Model, FNetPhysFixture::ServerWorldIndex);
	}, ENetPhysHostCapability::Pawn);

	const FString FastStepId = PawnStand::MakeCaseId(TEXT("SC-PWN-08a"), Model);
	Case(PawnStand::MakeCaseName(FastStepId, TEXT("Hold and release with 60 Hz physics"), Model), [this, Context, FastStepId, Model]()
	{
		FHoldVariant Variant;
		Variant.StepRate = 60;
		RunHoldRelease(Context, FastStepId, Model, Variant);
	}, ENetPhysHostCapability::Pawn);

	const FString FastClientId = PawnStand::MakeCaseId(TEXT("SC-PWN-08b"), Model);
	Case(PawnStand::MakeCaseName(FastClientId, TEXT("Hold and release with the clients at twice the step rate"), Model), [this, Context, FastClientId, Model]()
	{
		FHoldVariant Variant;
		Variant.TicksPerFrame = 2;
		RunHoldRelease(Context, FastClientId, Model, Variant);
	}, ENetPhysHostCapability::Pawn);

	const FString SlowClientId = PawnStand::MakeCaseId(TEXT("SC-PWN-08c"), Model);
	Case(PawnStand::MakeCaseName(SlowClientId, TEXT("Hold and release with the clients at half the step rate"), Model), [this, Context, SlowClientId, Model]()
	{
		FHoldVariant Variant;
		Variant.FramePeriod = 2;
		RunHoldRelease(Context, SlowClientId, Model, Variant);
	}, ENetPhysHostCapability::Pawn);
}

int32 FNetPhysScenarioPawnSpec::LogResims(const int32 Before[2])
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumOwnerResims = Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient)) - Before[PawnStand::OwnerClient];
	const int32 NumObserverResims = Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient)) - Before[PawnStand::ObserverClient];
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	return NumOwnerResims + NumObserverResims;
}

void FNetPhysScenarioPawnSpec::RunIdle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bPerStepQuantization, bool bRaisedLevels)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (bPerStepQuantization)
	{
		Options.CVars.Add({ TEXT("np2.Quantization.Enabled"), TEXT("1") });
	}
	if (!PawnStand::SetUpScene(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysPawnParams Params = PawnStand::MakePawnParams(Model, FVector(0.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient);
	Params.bRaiseQuantization = bRaisedLevels;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Pawn);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBefore[2] = { Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient)), Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient)) };
	FNetPhysStateRow RestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, RestRow);

	Scenario.BeginPhase(TEXT("idle"));
	PawnStand::Tick(Scenario, Trace, Fixture, 300);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.EndPhase();

	FNetPhysStateRow EndRow;
	const bool bStayed = PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, EndRow) && FVector::Dist(EndRow.Position, RestRow.Position) <= 0.5;
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bStayed, FString::Printf(TEXT("on the server the idle pawn is %.3f cm from where it rested 11 s before (at most 0.5 cm expected)"), FVector::Dist(EndRow.Position, RestRow.Position))))
	{
		return;
	}
	/** Per-step quantization snaps a body it has taken hold of to the grid of the wire after every step: 1/128 cm for two decimals. The rows from the pawn's spawn on are read: at rest the pawn is on the grid without it. */
	int32 NumRows = 0;
	int32 NumRowsOffGrid = 0;
	for (int32 ServerFrame = StartFrame - 400; ServerFrame <= EndRow.ServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, ServerFrame, ENetPhysPass::Last, Row))
		{
			const FVector Scaled = Row.Position * 128.0;
			const bool bOnGrid = FMath::Abs(Scaled.X - FMath::RoundToDouble(Scaled.X)) <= 1.0e-3 && FMath::Abs(Scaled.Y - FMath::RoundToDouble(Scaled.Y)) <= 1.0e-3 && FMath::Abs(Scaled.Z - FMath::RoundToDouble(Scaled.Z)) <= 1.0e-3;
			++NumRows;
			NumRowsOffGrid += bOnGrid ? 0 : 1;
		}
	}
	LogValue(TEXT("ServerRows"), NumRows);
	LogValue(TEXT("ServerRowsOffGrid"), NumRowsOffGrid);
	if (bPerStepQuantization && !Check(*PawnStand::MakeId(CaseId, TEXT("Grid")), NumRows > 0 && NumRowsOffGrid == 0, FString::Printf(TEXT("%d of the %d server rows of the pawn since it spawned are off the grid of 1/128 cm (none expected: per-step quantization has taken hold of the pawn)"), NumRowsOffGrid, NumRows)))
	{
		return;
	}
	const int32 NumResims = LogResims(ResimsBefore);
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), NumResims == 0, FString::Printf(TEXT("owner and observer resimulated %d times in 11 s with the pawn idle on the floor and per-step quantization %s (none expected)"), NumResims, bPerStepQuantization ? TEXT("on") : TEXT("off")));
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("2"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioPawnSpec::RunHoldRelease(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, const FHoldVariant& Variant)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Variant.StepRate != 30)
	{
		Options.PhysicsSettings.AsyncFixedTimeStepSize = 1.0f / static_cast<float>(Variant.StepRate);
	}
	if (!FrameRatioScenes::SetUpFixtureWithFloor(*this, Options, Variant.Mix))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(-1000.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient));
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const float StepSeconds = Fixture.GetStepSeconds();
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	int32 ClientLagEngineFrames = LagFrames;
	if (Variant.TicksPerFrame != 1 || Variant.FramePeriod != 1)
	{
		/** A client's frames take FramePeriod / TicksPerFrame of a step and its clock keeps the server's rate; its packets are held about as long as before. */
		const int32 ClientLagTicks = FMath::CeilToInt32(static_cast<float>(LagFrames * Variant.TicksPerFrame) / static_cast<float>(Variant.FramePeriod));
		ClientLagEngineFrames = FMath::CeilToInt32(static_cast<float>(ClientLagTicks * Variant.FramePeriod) / static_cast<float>(Variant.TicksPerFrame));
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			Fixture.SetFrameSeconds(ClientWorld, StepSeconds * static_cast<float>(Variant.FramePeriod) / static_cast<float>(Variant.TicksPerFrame));
			Fixture.SetTickCadence(ClientWorld, Variant.TicksPerFrame, Variant.FramePeriod);
			Fixture.SetLagFrames(ClientWorld, static_cast<uint32>(ClientLagTicks));
		}
		Fixture.TickFrames(150);
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	const int32 TracedPawn = Trace.Track(Pawn);
	Trace.Sample(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	FNetPhysStateRow RestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, RestRow);

	/** One second of press, two of steady, one of release and three of tail, whatever the step. */
	const int32 FramesPerSecond = Variant.StepRate;
	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(HoldInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, FramesPerSecond);
	Scenario.BeginPhase(TEXT("steady"));
	PawnStand::Tick(Scenario, Trace, Fixture, 2 * FramesPerSecond);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, FramesPerSecond);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 3 * FramesPerSecond);
	Scenario.EndPhase();

	FNetPhysStateRow EndRow;
	const bool bMoved = PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, EndRow) && EndRow.Position.X > RestRow.Position.X + 500.0;
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bMoved, FString::Printf(TEXT("on the server the pawn went from x %.1f to x %.1f (more than 500 cm expected)"), RestRow.Position.X, EndRow.Position.X)))
	{
		return;
	}

	/** The start as each world's game thread drew it: the first engine frame with the pawn 1 cm from where that world drew it at rest. */
	int32 StartSamples[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	for (int32 WorldIndex = 0; WorldIndex < 3; ++WorldIndex)
	{
		FVector DrawnRest = FVector::ZeroVector;
		if (Trace.GetPosition(0, WorldIndex, TracedPawn, DrawnRest))
		{
			StartSamples[WorldIndex] = Trace.FindFirstMove(WorldIndex, TracedPawn, DrawnRest, 1.0, 1);
		}
	}
	const int32 ServerStart = StartSamples[FNetPhysFixture::ServerWorldIndex];
	const int32 OwnerStart = StartSamples[OwnerWorld];
	const int32 ObserverStart = StartSamples[ObserverWorld];
	LogValue(TEXT("OwnerDrawnStartFrame"), OwnerStart);
	LogValue(TEXT("ServerDrawnStartFrame"), ServerStart);
	LogValue(TEXT("ObserverDrawnStartFrame"), ObserverStart);
	/** Lag plus buffer in engine frames: what the observer's packets are held, the tick offset buffer, and the frames a slow client does not tick on. */
	const int32 BufferFrames = FMath::CeilToInt32(PawnStand::TickOffsetBufferSeconds / static_cast<double>(StepSeconds));
	const int32 MaxDelayFrames = ClientLagEngineFrames + BufferFrames + (Variant.FramePeriod - 1) + FrameRatioScenes::GetExtraDelayFrames(Fixture, PawnStand::ObserverClient);
	LogValue(TEXT("ObserverDelayFrames"), ObserverStart - ServerStart);
	LogValue(TEXT("MaxObserverDelayFrames"), MaxDelayFrames);
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), ServerStart != INDEX_NONE && ObserverStart != INDEX_NONE && ObserverStart - ServerStart <= MaxDelayFrames,
		FString::Printf(TEXT("the observer drew the pawn's start on engine frame %d of the script and the server on frame %d: %d frames apart, at most lag plus buffer = %d expected (the owner drew it on frame %d)"), ObserverStart, ServerStart, ObserverStart - ServerStart, MaxDelayFrames, OwnerStart));
	LogResims(ResimsBefore);
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("2"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (Variant.Mix.IsMixed())
	{
		FrameRatioScenes::Judge(*this, Scenario, *CaseId, PawnCeilings::Find(Variant.Mix.SceneCaseId), Variant.Mix);
	}
	else
	{
		PawnStand::Judge(*this, Scenario, CaseId);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioPawnSpec::PollInputHistory(UE::NetPhysics::Tests::FNetPhysBodyId Pawn, int32 WorldIndex, TMap<int32, FNetPhysPawnHistoryEntry>& InOutEntries)
{
	const UE::NetPhysics::Tests::IHost& Host = Fixture.GetHost();
	const int32 UpcomingFrame = Fixture.GetUpcomingServerFrame(WorldIndex);
	for (int32 ServerFrame = UpcomingFrame - 30; ServerFrame < UpcomingFrame; ++ServerFrame)
	{
		const FNetPhysPawnHistoryEntry Entry = Host.GetPawnHistoryEntry(Pawn, WorldIndex, /*bStateHistory*/ false, ServerFrame);
		if (Entry.bIsValid && Entry.DataServerFrame == ServerFrame)
		{
			InOutEntries.Add(ServerFrame, Entry);
		}
	}
}

void FNetPhysScenarioPawnSpec::PlayInputSteps(UE::NetPhysics::Tests::FNetPhysScenario& Scenario, UE::NetPhysics::Tests::PawnStand::FDrawnTrace& Trace, UE::NetPhysics::Tests::FNetPhysBodyId Pawn, TConstArrayView<FInputStep> Steps, TMap<int32, FNetPhysPawnHistoryEntry>& InOutObserverInputs)
{
	using namespace UE::NetPhysics::Tests;

	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	for (int32 StepIndex = 0; StepIndex < Steps.Num(); ++StepIndex)
	{
		Fixture.GetHost().SetPawnMoveInput(Pawn, FVector2D(Steps[StepIndex].MoveX, 0.0));
		for (int32 FrameIndex = 0; FrameIndex < Steps[StepIndex].NumFrames; ++FrameIndex)
		{
			PawnStand::Tick(Scenario, Trace, Fixture, 1);
			PollInputHistory(Pawn, ObserverWorld, InOutObserverInputs);
		}
	}
}

void FNetPhysScenarioPawnSpec::RunPulses(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, bool bObserverHears)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(0.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient));
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Pawn);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 FirstInputFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };

	/** Taps of one, two and three frames in both directions; two pulses of a third of a second; four reversals at full swing. 17 edges in all. */
	static const FInputStep Taps[] = { { 1, 1.0f }, { 9, 0.0f }, { 2, 1.0f }, { 8, 0.0f }, { 1, -1.0f }, { 9, 0.0f }, { 3, 1.0f }, { 12, 0.0f } };
	static const FInputStep Pulses[] = { { 10, 0.8f }, { 10, 0.0f }, { 10, 0.8f }, { 10, 0.0f } };
	static const FInputStep Reversals[] = { { 15, 0.8f }, { 15, -0.8f }, { 15, 0.8f }, { 15, -0.8f } };
	static const FInputStep Tail[] = { { 90, 0.0f } };
	static constexpr int32 NumScriptEdges = 17;
	TMap<int32, FNetPhysPawnHistoryEntry> ObserverInputs;
	Fixture.SetDropIncomingPackets(ObserverWorld, !bObserverHears);
	Scenario.BeginPhase(TEXT("taps"));
	PlayInputSteps(Scenario, Trace, Pawn, Taps, ObserverInputs);
	Scenario.BeginPhase(TEXT("pulses"));
	PlayInputSteps(Scenario, Trace, Pawn, Pulses, ObserverInputs);
	Scenario.BeginPhase(TEXT("reversals"));
	PlayInputSteps(Scenario, Trace, Pawn, Reversals, ObserverInputs);
	const int32 LastInputFrame = Fixture.GetUpcomingServerFrame(OwnerWorld) + 5;
	Fixture.SetDropIncomingPackets(ObserverWorld, false);
	Scenario.BeginPhase(TEXT("tail"));
	PlayInputSteps(Scenario, Trace, Pawn, Tail, ObserverInputs);
	Scenario.EndPhase();

	/** The edges as the owner's physics thread built them: the server frames whose input differs from the one of the frame before. */
	const TArray<FNetPhysPawnCallbackRow> OwnerRows = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	TMap<int32, float> OwnerValues;
	for (int32 RowIndex = 0; RowIndex < OwnerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = OwnerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && Row.ServerFrame >= FirstInputFrame - 1 && Row.ServerFrame <= LastInputFrame)
		{
			OwnerValues.Add(Row.ServerFrame, Row.Value);
		}
	}
	int32 NumEdges = 0;
	int32 NumEdgesAtObserver = 0;
	int32 FirstMissingEdgeFrame = INDEX_NONE;
	for (int32 ServerFrame = FirstInputFrame; ServerFrame <= LastInputFrame; ++ServerFrame)
	{
		const float* Value = OwnerValues.Find(ServerFrame);
		const float* PreviousValue = OwnerValues.Find(ServerFrame - 1);
		if (Value == nullptr || PreviousValue == nullptr || *Value == *PreviousValue)
		{
			continue;
		}
		++NumEdges;
		const FNetPhysPawnHistoryEntry* ObserverEntry = ObserverInputs.Find(ServerFrame);
		if (ObserverEntry != nullptr && (ObserverEntry->Flags & 1) != 0 && ObserverEntry->Value == *Value)
		{
			++NumEdgesAtObserver;
		}
		else if (FirstMissingEdgeFrame == INDEX_NONE)
		{
			FirstMissingEdgeFrame = ServerFrame;
		}
	}
	LogValue(TEXT("OwnerEdges"), NumEdges);
	LogValue(TEXT("EdgesAtObserver"), NumEdgesAtObserver);
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), NumEdges == NumScriptEdges, FString::Printf(TEXT("the owner's physics thread built %d input edges of the %d the script made"), NumEdges, NumScriptEdges)))
	{
		return;
	}

	const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, OwnerRows, FirstInputFrame, LastInputFrame);
	LogValue(TEXT("ServerFramesCompared"), Comparison.NumServerFrames);
	LogValue(TEXT("ServerFramesEqual"), Comparison.NumEqual);
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), Comparison.NumServerFrames == LastInputFrame - FirstInputFrame + 1 && Comparison.NumEqual == Comparison.NumServerFrames,
		FString::Printf(TEXT("the server applied an input on %d of the %d server frames of the script, %s (the owner's input of the same frame on every frame expected, so every edge on its frame)"), Comparison.NumServerFrames, LastInputFrame - FirstInputFrame + 1, *NpcRows::DescribeInputs(Comparison)));
	Check(*PawnStand::MakeId(CaseId, TEXT("2")), NumEdgesAtObserver == NumEdges,
		FString::Printf(TEXT("the observer's input history held a received input with the owner's value for %d of the %d edge frames; the first one missing is script frame %d (every edge expected)"), NumEdgesAtObserver, NumEdges, FirstMissingEdgeFrame == INDEX_NONE ? INDEX_NONE : FirstMissingEdgeFrame - FirstInputFrame));
	LogResims(ResimsBefore);
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("3"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	if (bObserverHears)
	{
		PawnStand::Judge(*this, Scenario, CaseId);
	}
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
	NpcRows::AddToHash(RecorderHash, Comparison);
	RecorderHash.Add(NumEdgesAtObserver);
}

void FNetPhysScenarioPawnSpec::RunClamped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	/** The client sends 0.8 and the server's validation lets 0.5 through. */
	static constexpr float SentInput = 0.8f;
	static constexpr float ClampedInput = 0.5f;
	FNetPhysPawnParams Params = PawnStand::MakePawnParams(Model, FVector(-1500.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient);
	Params.ValidationClamp = ClampedInput;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Pawn);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	FNetPhysStateRow RestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, RestRow);

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(SentInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, 15);
	Scenario.BeginPhase(TEXT("steady"));
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 120);
	Scenario.EndPhase();

	/** What the server simulated with: the largest move of a forward step. */
	const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex);
	float MaxServerMove = 0.0f;
	for (int32 RowIndex = 0; RowIndex < ServerRows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Row = ServerRows[RowIndex];
		if (Row.Kind == ENetPhysPawnCallback::Simulate && Row.ServerFrame >= StartFrame)
		{
			MaxServerMove = FMath::Max(MaxServerMove, FMath::Abs(Row.Value));
		}
	}
	FNetPhysStateRow EndRow;
	const bool bHasEnd = PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, EndRow);
	const double ServerTravelCm = EndRow.Position.X - RestRow.Position.X;
	LogValue(TEXT("MaxServerMove"), MaxServerMove);
	LogValue(TEXT("ServerTravelCm"), ServerTravelCm);
	/** 1.5 s at 0.5 takes the pawn about 5 m; at the 0.8 the client sent it would go 24 m. */
	const bool bClamped = bHasEnd && FMath::IsNearlyEqual(MaxServerMove, ClampedInput, 1.0e-4f) && ServerTravelCm > 300.0 && ServerTravelCm < 800.0;
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bClamped, FString::Printf(TEXT("the server simulated with a move of at most %.3f and took the pawn %.1f cm (a move of %.1f and between 300 and 800 cm expected: the client sent %.1f)"), MaxServerMove, ServerTravelCm, ClampedInput, SentInput)))
	{
		return;
	}
	FNetPhysStateRow OwnerEndRow;
	PawnStand::FindLatestState(Recorder, OwnerWorld, Pawn, OwnerEndRow);
	LogValue(TEXT("OwnerEndX"), OwnerEndRow.Position.X - RestRow.Position.X);
	LogResims(ResimsBefore);
	if (RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("1"))))
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	PawnStand::Judge(*this, Scenario, CaseId);
	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysScenarioPawnSpec::RunHitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const FString& CaseId, ENetPhysPawnModel Model, int32 HitchWorld)
{
	using namespace UE::NetPhysics::Tests;

	if (!PawnStand::SetUpScene(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnStand::MakePawnParams(Model, FVector(-2000.0, 0.0, PawnStand::RestZ), PawnStand::OwnerClient));
	const FNetPhysBodyId Pawns[] = { Pawn };
	if (!PawnStand::FinishSetUp(*this, Pawns))
	{
		return;
	}

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(PawnStand::ObserverClient);
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Pawn, TEXT("Pawn"));
	PawnStand::FDrawnTrace Trace;
	Trace.Track(Pawn);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 ResimsBefore[2] = { Recorder.NumResims(OwnerWorld), Recorder.NumResims(ObserverWorld) };
	const int32 OwnerHeadsBefore = Recorder.NumResimHeads(OwnerWorld);
	FNetPhysStateRow RestRow;
	PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, RestRow);

	Scenario.BeginPhase(TEXT("press"));
	Host.SetPawnMoveInput(Pawn, FVector2D(HoldInput, 0.0));
	PawnStand::Tick(Scenario, Trace, Fixture, 20);
	/** The hitch: the world does not tick for nine frames and then ticks once with the time of all ten. */
	Scenario.BeginPhase(TEXT("hitch"));
	Fixture.ResetStatusSummaries();
	const float FrameSeconds = Fixture.GetFrameSeconds(HitchWorld);
	Fixture.SetTickCadence(HitchWorld, 0, 1);
	PawnStand::Tick(Scenario, Trace, Fixture, NumHitchFrames - 1);
	Fixture.SetTickCadence(HitchWorld, 1, 1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds * static_cast<float>(NumHitchFrames));
	PawnStand::Tick(Scenario, Trace, Fixture, 1);
	Fixture.SetFrameSeconds(HitchWorld, FrameSeconds);
	const int32 HitchEndFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	LogValue(TEXT("ServerFrameAfterHitch"), HitchEndFrame - StartFrame);
	LogValue(TEXT("OwnerFrameAfterHitch"), Fixture.GetUpcomingServerFrame(OwnerWorld) - StartFrame);
	Scenario.BeginPhase(TEXT("recover"));
	PawnStand::Tick(Scenario, Trace, Fixture, NumRecoverFrames);
	Scenario.BeginPhase(TEXT("late"));
	PawnStand::Tick(Scenario, Trace, Fixture, 15);
	Scenario.BeginPhase(TEXT("release"));
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	PawnStand::Tick(Scenario, Trace, Fixture, 30);
	Scenario.BeginPhase(TEXT("tail"));
	PawnStand::Tick(Scenario, Trace, Fixture, 90);
	Scenario.EndPhase();

	FNetPhysStateRow EndRow;
	const bool bMoved = PawnStand::FindLatestState(Recorder, FNetPhysFixture::ServerWorldIndex, Pawn, EndRow) && EndRow.Position.X > RestRow.Position.X + 500.0;
	if (!Check(*PawnStand::MakeId(CaseId, TEXT("Script")), bMoved, FString::Printf(TEXT("on the server the pawn went from x %.1f to x %.1f (more than 500 cm expected)"), RestRow.Position.X, EndRow.Position.X)))
	{
		return;
	}
	/** Recovered: with the direction still held, each client's first simulation of a server frame is back within the bound a converged client keeps. */
	const double OwnerLateCm = Scenario.GetMeasure(TEXT("late"), TEXT("Pawn"), PawnStand::OwnerClient, ENetPhysScenarioMeasure::FirstBeliefError);
	const double ObserverLateCm = Scenario.GetMeasure(TEXT("late"), TEXT("Pawn"), PawnStand::ObserverClient, ENetPhysScenarioMeasure::FirstBeliefError);
	LogValue(TEXT("OwnerLateFirstBeliefCm"), OwnerLateCm);
	LogValue(TEXT("ObserverLateFirstBeliefCm"), ObserverLateCm);
	Check(*PawnStand::MakeId(CaseId, TEXT("1")), OwnerLateCm >= 0.0 && OwnerLateCm <= RestRule::ThresholdCm && ObserverLateCm >= 0.0 && ObserverLateCm <= RestRule::ThresholdCm,
		FString::Printf(TEXT("from %d frames after a hitch of %d frames of world %d, the first simulation of a server frame has the pawn up to %.2f cm from the server's on the owner and %.2f cm on the observer (at most %.1f cm expected on both)"), NumRecoverFrames, NumHitchFrames, HitchWorld, OwnerLateCm, ObserverLateCm, RestRule::ThresholdCm));
	LogResims(ResimsBefore);
	/** Reported: where server and owner have the pawn on the last frame of the hitch, the owner in its first and in its last simulation of it, and every resimulation of the owner. */
	FNetPhysStateRow ServerHitchRow;
	FNetPhysStateRow OwnerFirstHitchRow;
	FNetPhysStateRow OwnerLastHitchRow;
	Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, HitchEndFrame - 1, ENetPhysPass::Last, ServerHitchRow);
	Recorder.FindState(OwnerWorld, Pawn.Index, HitchEndFrame - 1, ENetPhysPass::First, OwnerFirstHitchRow);
	Recorder.FindState(OwnerWorld, Pawn.Index, HitchEndFrame - 1, ENetPhysPass::Last, OwnerLastHitchRow);
	LogValue(TEXT("ServerHitchEndX"), ServerHitchRow.Position.X - RestRow.Position.X);
	LogValue(TEXT("OwnerFirstHitchEndX"), OwnerFirstHitchRow.Position.X - RestRow.Position.X);
	LogValue(TEXT("OwnerLastHitchEndX"), OwnerLastHitchRow.Position.X - RestRow.Position.X);
	LogValue(TEXT("OwnerHitchEndStepSeconds"), OwnerFirstHitchRow.StepSeconds);
	/** Reported: which replication modes took effect for the pawn on each client from the hitch on, as bits (1 Default, 2 PredictiveInterpolation, 4 Resimulation), and the fallback reasons and results seen. */
	const FNetPhysBodyStatusSummary OwnerSummary = Fixture.GetStatusSummary(Pawn, PawnStand::OwnerClient);
	const FNetPhysBodyStatusSummary ObserverSummary = Fixture.GetStatusSummary(Pawn, PawnStand::ObserverClient);
	LogValue(TEXT("OwnerEffectiveModesSeen"), static_cast<double>(OwnerSummary.EffectiveModesSeen));
	LogValue(TEXT("OwnerFallbackReasonsSeen"), static_cast<double>(OwnerSummary.FallbackReasonsSeen));
	LogValue(TEXT("OwnerResultsSeen"), static_cast<double>(OwnerSummary.ResultsSeen));
	LogValue(TEXT("ObserverEffectiveModesSeen"), static_cast<double>(ObserverSummary.EffectiveModesSeen));
	LogValue(TEXT("ObserverFallbackReasonsSeen"), static_cast<double>(ObserverSummary.FallbackReasonsSeen));
	LogValue(TEXT("ObserverResultsSeen"), static_cast<double>(ObserverSummary.ResultsSeen));
	const int32 NumOwnerHeads = Recorder.NumResimHeads(OwnerWorld);
	for (int32 ResimIndex = ResimsBefore[PawnStand::OwnerClient]; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		const FString Prefix = FString::Printf(TEXT("OwnerResim%d"), ResimIndex - ResimsBefore[PawnStand::OwnerClient]);
		LogValue(*(Prefix + TEXT(".StartFrame")), Resim.StartServerFrame - StartFrame);
		LogValue(*(Prefix + TEXT(".Steps")), Resim.NumSteps);
		for (int32 HeadIndex = OwnerHeadsBefore; HeadIndex < NumOwnerHeads; ++HeadIndex)
		{
			const FNetPhysResimHeadRow Head = Recorder.GetResimHead(OwnerWorld, HeadIndex);
			if (Head.ResimIndex == ResimIndex && Head.BodyIndex == Pawn.Index)
			{
				LogValue(*(Prefix + TEXT(".HeadCm")), FVector::Dist(Head.PositionAfter, Head.PositionBefore));
			}
		}
	}
	/** The case that judges the rest alone has no ceilings; its rows are hashed as the scene's are. */
	if (!RestRule::Judge(Scenario, CaseId, *PawnStand::MakeId(CaseId, TEXT("2"))))
	{
		PawnStand::Judge(*this, Scenario, CaseId);
	}
	if (HitchWorld != OwnerWorld)
	{
		Recorder.AddRowsToHash(RecorderHash, StartFrame);
		return;
	}
	/** The owner's rows after its own hitch do not repeat from run to run: the frames it catches up in the tick of the hitch come out a few hundredths of a centimetre apart. The server's and the observer's rows do. */
	const int32 BodiesToSkip[] = { Pawn.Index };
	Recorder.AddRowsToHash(RecorderHash, StartFrame, BodiesToSkip);
	for (int32 ServerFrame = StartFrame; ServerFrame <= EndRow.ServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow ObserverRow;
		if (Recorder.FindState(ObserverWorld, Pawn.Index, ServerFrame, ENetPhysPass::Last, ObserverRow))
		{
			RecorderHash.Add(ServerFrame - StartFrame);
			RecorderHash.Add(ObserverRow.Position.X);
			RecorderHash.Add(ObserverRow.Position.Y);
			RecorderHash.Add(ObserverRow.Position.Z);
		}
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
