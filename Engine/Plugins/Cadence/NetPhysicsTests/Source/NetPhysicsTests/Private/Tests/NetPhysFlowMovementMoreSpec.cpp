// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Engine/ReplicatedState.h"
#include "Misc/AutomationTest.h"
#include "Net/Core/Connection/NetEnums.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysRestRule.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Movement beyond the server gather: what a client receives for a body, what it does with it, and what stops it. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowMovementMoreSpec, "Flow.Movement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** MOV-03 and MOV-11: one drifting, turning Resimulation body per quantization level around Origin; the received state is held against the server's state of the same frame. */
	void RunQuantizationLevels(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EReplicationSystem ReplicationSystem, const FVector& Origin, bool bJudgeTenSeconds);
	/** MOV-04: a Resimulation body while states arrive, while none arrive, and when they arrive again. */
	void RunTargetLifecycle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-10 with physics replication as given; its control runs it with p.SkipPhysicsReplication 1 from the first write on. */
	void RunServerWrites(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bReplicationSkipped);

	/** What the owner received for a body over some frames. */
	struct FStateCount
	{
		int32 NumStates = 0;
		int32 NumUnstamped = 0;
		/** The largest step between the server frames of two states received one after the other. */
		int32 MaxFrameGap = 0;
	};
	/** Ticks NumEngineFrames and counts the states the owner receives for the body, told apart by the server frame its replicated movement carries. */
	FStateCount CountReceivedStates(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumEngineFrames);

	/** MOV-02a: a body asleep for longer than the state cache keeps an entry nobody reads, then woken by the server. */
	void RunRestLongerThanCacheLinger(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-02b: the server gathers no movement for longer than the cache keeps an entry, then gathers again. */
	void RunGatherPauseLongerThanCacheLinger(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-05a: an older, a duplicate and a newer state handed to a PredictiveInterpolation body that holds a target. */
	void RunStaleStatesInterpolated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-05b: an older state handed to a Resimulation body. */
	void RunStaleStateResimulated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-06: two Resimulation bodies replicated ten times a second. */
	void RunLowUpdateFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-07a, MOV-07b and MOV-07e: the server stops replicating the movement of a body in Mode, and starts again; a case judges the status, the correction or both. */
	void RunMovementReplicationOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode Mode, bool bJudgeStatus, bool bJudgeCorrection);
	/** MOV-07c: the server turns the body's physics off, moves it, and turns it on again. */
	void RunPhysicsOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-07d: p.SkipPhysicsReplication 1 for a while. */
	void RunReplicationSkipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-08 and MOV-08b: a welded child and a child attached without a weld; MOV-08b judges where the welded pair ends on the client. */
	void RunAttachedBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeWeldedPair);
	/** MOV-09a: a body relevant by distance, moved out of every client's range and back. */
	void RunRelevancy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-09b and MOV-09c: a body in Mode dormant for replication, moved on the owner meanwhile, then woken. */
	void RunDormancy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode Mode);
	/** MOV-12: the server writes a force or a velocity on the owner's predicted pawn from the game thread every frame for two seconds. */
	void RunServerWritesOnPredictedPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bWriteVelocity);
	/** MOV-13a: the owner's pawn with bReplicatePhysicsToAutonomousProxy off on the owner. */
	void RunPawnWithoutOwnerPhysics(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-13d: a possessed pawn that has no network physics component. */
	void RunPawnWithoutNetworkPhysics(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** MOV-13b and MOV-13c: a body a client owns as autonomous proxy, with the flag on and then off; MOV-13c judges the status after the flag went off. */
	void RunOwnedBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeToggleStatus);

	/** Sets the fixture up, spawns the bodies and ticks until every client has them and 30 more steps ran; false when the fixture could not get there. */
	bool StartBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> BodyParams, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies, bool bWithFloor);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr double DisplacementCm = 50.0;
	/** Resimulations on the owner in the two seconds the server writes a force and a velocity: 15 and 11 in the first clean run, times 1.5. */
	static constexpr int32 MaxResimsWhileServerWritesForce = 23;
	static constexpr int32 MaxResimsWhileServerWritesVelocity = 17;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowMovementMoreSpec)

void FNetPhysFlowMovementMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("MOV-03a Quantization level per actor on Iris"), [this, Context]()
		{
			RunQuantizationLevels(Context, TEXT("MOV-03a"), EReplicationSystem::Iris, FVector(0.0, 0.0, 300.0), /*bJudgeTenSeconds*/ true);
		}, ENetPhysHostCapability::Body);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("MOV-03a")))
		{
			Case(TEXT("MOV-03ar Quantization level per actor on Iris, the owner's bodies stay where the server has them"), [this, Context]()
			{
				RunQuantizationLevels(Context, TEXT("MOV-03ar"), EReplicationSystem::Iris, FVector(0.0, 0.0, 300.0), /*bJudgeTenSeconds*/ true);
			}, ENetPhysHostCapability::Body);
		}

		Case(TEXT("MOV-03b Quantization level per actor on the generic replication system"), [this, Context]()
		{
			RunQuantizationLevels(Context, TEXT("MOV-03b"), EReplicationSystem::Generic, FVector(0.0, 0.0, 300.0), /*bJudgeTenSeconds*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-04 Target lifecycle on the client"), [this, Context]()
		{
			RunTargetLifecycle(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-10 Server-side impulse, velocity and force from the game thread"), [this, Context]()
		{
			RunServerWrites(Context, /*bReplicationSkipped*/ false);
		}, Needs);

		Control(TEXT("MOV-10"), { TEXT("MOV-10.1.Default"), TEXT("MOV-10.1.PredictiveInterpolation"), TEXT("MOV-10.1.Resimulation"), TEXT("MOV-10.2.Default"), TEXT("MOV-10.2.PredictiveInterpolation"), TEXT("MOV-10.2.Resimulation"),
			TEXT("MOV-10.3.Default"), TEXT("MOV-10.3.PredictiveInterpolation"), TEXT("MOV-10.3.Resimulation") }, [this, Context]()
		{
			RunServerWrites(Context, /*bReplicationSkipped*/ true);
		}, Needs);

		Case(TEXT("MOV-02a Body at rest longer than the cache linger"), [this, Context]()
		{
			RunRestLongerThanCacheLinger(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-02b Movement not gathered for longer than the cache linger"), [this, Context]()
		{
			RunGatherPauseLongerThanCacheLinger(Context);
		}, Needs);

		Case(TEXT("MOV-05a Out-of-order and duplicate states, PredictiveInterpolation"), [this, Context]()
		{
			RunStaleStatesInterpolated(Context);
		}, Needs);

		Case(TEXT("MOV-05b Out-of-order state, Resimulation"), [this, Context]()
		{
			RunStaleStateResimulated(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-06 Net update frequency 10 Hz"), [this, Context]()
		{
			RunLowUpdateFrequency(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-07a Movement replication off, PredictiveInterpolation"), [this, Context]()
		{
			RunMovementReplicationOff(Context, TEXT("MOV-07a"), EPhysicsReplicationMode::PredictiveInterpolation, /*bJudgeStatus*/ true, /*bJudgeCorrection*/ true);
		}, Needs);

		Case(TEXT("MOV-07b Movement replication off, Resimulation"), [this, Context]()
		{
			RunMovementReplicationOff(Context, TEXT("MOV-07b"), EPhysicsReplicationMode::Resimulation, /*bJudgeStatus*/ false, /*bJudgeCorrection*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-07e Movement replication off, Resimulation, no target reported"), [this, Context]()
		{
			RunMovementReplicationOff(Context, TEXT("MOV-07e"), EPhysicsReplicationMode::Resimulation, /*bJudgeStatus*/ true, /*bJudgeCorrection*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-07c Physics off"), [this, Context]()
		{
			RunPhysicsOff(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-07d Physics replication skipped by console variable"), [this, Context]()
		{
			RunReplicationSkipped(Context);
		}, Needs);

		Case(TEXT("MOV-08 Welded child and attached actor"), [this, Context]()
		{
			RunAttachedBodies(Context, /*bJudgeWeldedPair*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-08b Welded pair moved on the server"), [this, Context]()
		{
			RunAttachedBodies(Context, /*bJudgeWeldedPair*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-09a Relevancy lost and regained"), [this, Context]()
		{
			RunRelevancy(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-09b Dormancy and wake, Resimulation"), [this, Context]()
		{
			RunDormancy(Context, TEXT("MOV-09b"), EPhysicsReplicationMode::Resimulation);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-09c Dormancy and wake, PredictiveInterpolation"), [this, Context]()
		{
			RunDormancy(Context, TEXT("MOV-09c"), EPhysicsReplicationMode::PredictiveInterpolation);
		}, Needs);

		Case(TEXT("MOV-12a Server writes a force every frame on a predicted pawn"), [this, Context]()
		{
			RunServerWritesOnPredictedPawn(Context, TEXT("MOV-12a"), /*bWriteVelocity*/ false);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("MOV-12b Server writes a velocity every frame on a predicted pawn"), [this, Context]()
		{
			RunServerWritesOnPredictedPawn(Context, TEXT("MOV-12b"), /*bWriteVelocity*/ true);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("MOV-12b")))
		{
			Case(TEXT("MOV-12br Server writes a velocity every frame on a predicted pawn, the pawn rests where the server has it"), [this, Context]()
			{
				RunServerWritesOnPredictedPawn(Context, TEXT("MOV-12br"), /*bWriteVelocity*/ true);
			}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("MOV-13a Pawn that takes no replicated physics as autonomous proxy"), [this, Context]()
		{
			RunPawnWithoutOwnerPhysics(Context);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("MOV-13b Owned body without a network physics component"), [this, Context]()
		{
			RunOwnedBody(Context, /*bJudgeToggleStatus*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-13d Pawn without a network physics component"), [this, Context]()
		{
			RunPawnWithoutNetworkPhysics(Context);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("MOV-13c Owned body: target removed when the flag goes off"), [this, Context]()
		{
			RunOwnedBody(Context, /*bJudgeToggleStatus*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("MOV-11 Body a long way from the origin"), [this, Context]()
		{
			RunQuantizationLevels(Context, TEXT("MOV-11"), EReplicationSystem::Iris, FVector(1000000.0, 0.0, 300.0), /*bJudgeTenSeconds*/ true);
		}, ENetPhysHostCapability::Body);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("MOV-11")))
		{
			Case(TEXT("MOV-11r Body a long way from the origin, the owner's bodies stay where the server has them"), [this, Context]()
			{
				RunQuantizationLevels(Context, TEXT("MOV-11r"), EReplicationSystem::Iris, FVector(1000000.0, 0.0, 300.0), /*bJudgeTenSeconds*/ true);
			}, ENetPhysHostCapability::Body);
		}
	});
}

bool FNetPhysFlowMovementMoreSpec::StartBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyParams> BodyParams, TArray<UE::NetPhysics::Tests::FNetPhysBodyId>& OutBodies, bool bWithFloor)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	if (bWithFloor)
	{
		Host.SpawnFloor(0.0f);
	}
	for (const FNetPhysBodyParams& Params : BodyParams)
	{
		OutBodies.Add(Host.SpawnBody(Params));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

void FNetPhysFlowMovementMoreSpec::RunQuantizationLevels(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EReplicationSystem ReplicationSystem, const FVector& Origin, bool bJudgeTenSeconds)
{
	using namespace UE::NetPhysics::Tests;

	struct FLevel
	{
		const TCHAR* Name;
		EVectorQuantization Vector;
		ERotatorQuantization Rotator;
		/** The step of the vector grid on Iris, which packs binary fractions, and on the generic system, which packs decimals. */
		double IrisGridCm;
		double GenericGridCm;
		double RotatorGridDegrees;
	};
	const FLevel Levels[] = {
		{ TEXT("WholeNumber"), EVectorQuantization::RoundWholeNumber, ERotatorQuantization::ByteComponents, 1.0, 1.0, 360.0 / 256.0 },
		{ TEXT("OneDecimal"), EVectorQuantization::RoundOneDecimal, ERotatorQuantization::ShortComponents, 1.0 / 8.0, 0.1, 360.0 / 65536.0 },
		{ TEXT("TwoDecimals"), EVectorQuantization::RoundTwoDecimals, ERotatorQuantization::ShortComponents, 1.0 / 128.0, 0.01, 360.0 / 65536.0 },
	};

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.Worlds.ReplicationSystem = ReplicationSystem;
	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(Levels); ++LevelIndex)
	{
		/** Off every grid in position and velocity, and turning about one axis so the rotation error is one rotator component's. */
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Location = Origin + FVector(0.37, 400.0 * LevelIndex + 0.61, 0.83);
		Params.LinearVelocity = FVector(37.3, -21.7, 0.0);
		Params.AngularVelocity = FVector(0.0, 0.0, 25.0);
		Params.bEnableGravity = false;
		Params.LocationQuantization = Levels[LevelIndex].Vector;
		Params.VelocityQuantization = Levels[LevelIndex].Vector;
		Params.RotationQuantization = Levels[LevelIndex].Rotator;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(Options, BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumResimsBefore = Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) + Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(ObserverClient));

	struct FWireError
	{
		int32 NumSamples = 0;
		double LocationCm = 0.0;
		double VelocityCmPerSecond = 0.0;
		double RotationDegrees = 0.0;
	};
	FWireError Errors[UE_ARRAY_COUNT(Levels)];
	constexpr int32 NumSampledFrames = 60;
	for (int32 Frame = 0; Frame < NumSampledFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(Levels); ++LevelIndex)
		{
			for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
			{
				FNetPhysReceivedMovement Received;
				FNetPhysStateRow ServerRow;
				if (!Host.GetReceivedMovement(Bodies[LevelIndex], ClientIndex, Received) || Received.ServerFrame <= 0
					|| !Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Bodies[LevelIndex].Index, Received.ServerFrame, ENetPhysPass::First, ServerRow))
				{
					continue;
				}
				FWireError& Error = Errors[LevelIndex];
				++Error.NumSamples;
				Error.LocationCm = FMath::Max(Error.LocationCm, (ServerRow.Position - Received.Location).GetAbs().GetMax());
				Error.VelocityCmPerSecond = FMath::Max(Error.VelocityCmPerSecond, (ServerRow.LinearVelocity - Received.LinearVelocity).GetAbs().GetMax());
				/** The angle from the vector part of the difference: the arc cosine of its scalar part cannot tell angles this small apart. */
				const FQuat Difference = ServerRow.Rotation.Inverse() * Received.Rotation;
				const double AngleRadians = 2.0 * FMath::Asin(FMath::Min(1.0, FVector(Difference.X, Difference.Y, Difference.Z).Size()));
				Error.RotationDegrees = FMath::Max(Error.RotationDegrees, FMath::RadiansToDegrees(AngleRadians));
			}
		}
	}

	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(Levels); ++LevelIndex)
	{
		const FLevel& Level = Levels[LevelIndex];
		const FWireError& Error = Errors[LevelIndex];
		const double VectorGrid = ReplicationSystem == EReplicationSystem::Iris ? Level.IrisGridCm : Level.GenericGridCm;
		/** A value rounded to a grid is at most half a step from the original; the margin is for the arithmetic of the comparison only. */
		const double MaxVectorError = 0.5 * VectorGrid + 0.0002;
		const double MaxRotationError = 0.5 * Level.RotatorGridDegrees + 0.0005;
		LogValue(*FString::Printf(TEXT("Samples.%s"), Level.Name), Error.NumSamples);
		LogValue(*FString::Printf(TEXT("LocationErrorCm.%s"), Level.Name), Error.LocationCm);
		LogValue(*FString::Printf(TEXT("VelocityErrorCmPerSecond.%s"), Level.Name), Error.VelocityCmPerSecond);
		LogValue(*FString::Printf(TEXT("RotationErrorDegrees.%s"), Level.Name), Error.RotationDegrees);
		Check(*FString::Printf(TEXT("%s.1.%s"), CaseId, Level.Name), Error.NumSamples > 0 && Error.LocationCm <= MaxVectorError,
			FString::Printf(TEXT("the received location is at most %.5f cm per axis from the server's of the same frame over %d samples; half the %.5f cm grid expected"), Error.LocationCm, Error.NumSamples, VectorGrid));
		Check(*FString::Printf(TEXT("%s.2.%s"), CaseId, Level.Name), Error.NumSamples > 0 && Error.VelocityCmPerSecond <= MaxVectorError,
			FString::Printf(TEXT("the received velocity is at most %.5f cm/s per axis from the server's of the same frame over %d samples; half the %.5f cm/s grid expected"), Error.VelocityCmPerSecond, Error.NumSamples, VectorGrid));
		Check(*FString::Printf(TEXT("%s.3.%s"), CaseId, Level.Name), Error.NumSamples > 0 && Error.RotationDegrees <= MaxRotationError,
			FString::Printf(TEXT("the received rotation is at most %.5f degrees from the server's of the same frame over %d samples; half the %.5f degree grid expected"), Error.RotationDegrees, Error.NumSamples, Level.RotatorGridDegrees));
	}

	if (bJudgeTenSeconds)
	{
		Fixture.TickPhysicsFrames(240);
		const int32 NumResims = Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient)) + Recorder.NumResims(FNetPhysFixture::GetClientWorldIndex(ObserverClient)) - NumResimsBefore;
		LogValue(TEXT("Resims"), NumResims);
		Check(*FString::Printf(TEXT("%s.4"), CaseId), NumResims == 0, FString::Printf(TEXT("owner and observer resimulated %d times in 10 s with nothing diverging, expected none"), NumResims));
		for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(Levels); ++LevelIndex)
		{
			/** The body drifts at a constant velocity the whole time: the owner's copy, started from a state rounded to the wire grid, has to stay with the server's. */
			const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[LevelIndex], OwnerClient);
			LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), Levels[LevelIndex].Name), ErrorCm);
			if (RestRule::IsJudgedHere(CaseId))
			{
				Check(*FString::Printf(TEXT("%s.5.%s"), CaseId, Levels[LevelIndex].Name), ErrorCm <= RestRule::RestCm,
					FString::Printf(TEXT("after 10 s the body on the owner is %.4f cm from the server's at the same server frame; within %.1f cm expected"), ErrorCm, RestRule::RestCm));
			}
		}
	}

	/** The generic replication system delays the first update of an actor by a random time, so the frame a client first has a body differs between runs: the client rows stay out of the hash there. */
	TArray<int32> BodiesWithUnrepeatableClientRows;
	for (int32 LevelIndex = 0; LevelIndex < UE_ARRAY_COUNT(Levels) && ReplicationSystem != EReplicationSystem::Iris; ++LevelIndex)
	{
		BodiesWithUnrepeatableClientRows.Add(Bodies[LevelIndex].Index);
	}
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame, BodiesWithUnrepeatableClientRows);
}

void FNetPhysFlowMovementMoreSpec::RunTargetLifecycle(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Fixture.ResetStatusSummaries();
	Fixture.TickPhysicsFrames(30);
	const FNetPhysBodyStatusSummary Receiving = Fixture.GetStatusSummary(Body, OwnerClient);
	const bool bAppliedThroughout = Receiving.NumPolls > 0 && Receiving.NumPollsWithTarget == Receiving.NumPolls
		&& Receiving.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation)
		&& Receiving.ResultsSeen == (1u << static_cast<uint32>(EPhysicsReplicationTargetResult::Applied))
		&& Receiving.FallbackReasonsSeen == (1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None));
	Check(TEXT("MOV-04.1"), bAppliedThroughout, FString::Printf(TEXT("while states arrive the body's status on the owner is a target, Resimulation, Applied and no fallback on every frame (%d of %d frames with a target, modes 0x%x, results 0x%x, fallback reasons 0x%x)"),
		Receiving.NumPollsWithTarget, Receiving.NumPolls, Receiving.EffectiveModesSeen, Receiving.ResultsSeen, Receiving.FallbackReasonsSeen));

	/** From here no state reaches the clients; ten frames let the packets already on their way arrive. */
	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickPhysicsFrames(10);
	FNetPhysReceivedMovement ReceivedBefore;
	Host.GetReceivedMovement(Body, OwnerClient, ReceivedBefore);
	Fixture.ResetStatusSummaries();
	const int32 NumResimsBeforeSilence = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(30);
	FNetPhysReceivedMovement ReceivedAfter;
	Host.GetReceivedMovement(Body, OwnerClient, ReceivedAfter);
	Check(TEXT("MOV-04.Script"), ReceivedBefore.ServerFrame > 0 && ReceivedAfter.ServerFrame == ReceivedBefore.ServerFrame,
		FString::Printf(TEXT("no state reached the owner while the server's packets were dropped (last received server frame %d before, %d after)"), ReceivedBefore.ServerFrame, ReceivedAfter.ServerFrame));

	const int32 NumResimsInSilence = Recorder.NumResims(OwnerWorld) - NumResimsBeforeSilence;
	const double ErrorInSilenceCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsInSilence"), NumResimsInSilence);
	LogValue(TEXT("OwnerErrorInSilenceCm"), ErrorInSilenceCm);
	Check(TEXT("MOV-04.2"), NumResimsInSilence == 0 && FMath::Abs(ErrorInSilenceCm - DisplacementCm) <= ToleranceCm,
		FString::Printf(TEXT("with no new state the last one is not applied again: the owner resimulated %d times (none expected) and the body moved %.0f cm on the owner is %.3f cm from the server's"), NumResimsInSilence, DisplacementCm, ErrorInSilenceCm));

	/** Characterization: the status outlives the target. A Resimulation target is consumed by the step that compares it, yet the status keeps reporting a target and Applied. */
	const FNetPhysBodyStatusSummary Silent = Fixture.GetStatusSummary(Body, OwnerClient);
	Check(TEXT("MOV-04.3"), Silent.NumPolls > 0 && Silent.NumPollsWithTarget == Silent.NumPolls && Silent.ResultsSeen == (1u << static_cast<uint32>(EPhysicsReplicationTargetResult::Applied)),
		FString::Printf(TEXT("with no state arriving and the body %.0f cm off, the status on the owner still reports a target and Applied (%d of %d frames with a target, results 0x%x)"), DisplacementCm, Silent.NumPollsWithTarget, Silent.NumPolls, Silent.ResultsSeen));

	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, false);
	const int32 NumResimsBeforeResume = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsAfterResume = Recorder.NumResims(OwnerWorld) - NumResimsBeforeResume;
	const double ErrorAfterResumeCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsAfterResume"), NumResimsAfterResume);
	LogValue(TEXT("OwnerErrorAfterResumeCm"), ErrorAfterResumeCm);
	Check(TEXT("MOV-04.4"), NumResimsAfterResume == 1 && ErrorAfterResumeCm <= ToleranceCm,
		FString::Printf(TEXT("once states arrive again the owner resimulated %d times (one expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumResimsAfterResume, ErrorAfterResumeCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunServerWrites(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bReplicationSkipped)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("Default"), TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		/** Damped, so each write moves the body about 150 cm and leaves it at rest: an interpolated body trails a moving server body by the client's lead, and is judged where it ends. */
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Mode = Modes[ModeIndex];
		Params.Location = FVector(0.0, 600.0 * ModeIndex, 300.0);
		Params.bEnableGravity = false;
		Params.LinearDamping = 2.0f;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	if (bReplicationSkipped)
	{
		Fixture.GetSettings().SetInt(TEXT("p.SkipPhysicsReplication"), 1);
	}

	const TCHAR* WriteNames[] = { TEXT("Impulse"), TEXT("Velocity"), TEXT("Force") };
	constexpr int32 NumForceFrames = 20;
	constexpr int32 NumFramesToRest = 150;
	for (int32 WriteIndex = 0; WriteIndex < UE_ARRAY_COUNT(WriteNames); ++WriteIndex)
	{
		FVector ServerStart[UE_ARRAY_COUNT(Modes)];
		for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
		{
			FNetPhysStateRow ServerRow;
			BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Bodies[ModeIndex], ServerRow);
			ServerStart[ModeIndex] = ServerRow.Position;
			if (WriteIndex == 0)
			{
				Host.AddBodyImpulse(Bodies[ModeIndex], FNetPhysFixture::ServerWorldIndex, FVector(300.0, 0.0, 0.0));
			}
			else if (WriteIndex == 1)
			{
				Host.SetBodyLinearVelocity(Bodies[ModeIndex], FNetPhysFixture::ServerWorldIndex, FVector(0.0, 0.0, 300.0));
			}
		}
		if (WriteIndex == 2)
		{
			for (int32 Frame = 0; Frame < NumForceFrames; ++Frame)
			{
				for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
				{
					Host.AddBodyForce(Bodies[ModeIndex], FNetPhysFixture::ServerWorldIndex, FVector(-600.0, 0.0, 0.0));
				}
				Fixture.TickFrames(1);
			}
		}
		Fixture.TickPhysicsFrames(NumFramesToRest);

		for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
		{
			FNetPhysStateRow ServerRow;
			BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Bodies[ModeIndex], ServerRow);
			const double ServerMovedCm = FVector::Dist(ServerRow.Position, ServerStart[ModeIndex]);
			const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[ModeIndex], OwnerClient);
			LogValue(*FString::Printf(TEXT("ServerMovedCm.%s.%s"), WriteNames[WriteIndex], ModeNames[ModeIndex]), ServerMovedCm);
			LogValue(*FString::Printf(TEXT("ServerSpeedAtEnd.%s.%s"), WriteNames[WriteIndex], ModeNames[ModeIndex]), ServerRow.LinearVelocity.Size());
			LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s.%s"), WriteNames[WriteIndex], ModeNames[ModeIndex]), ErrorCm);
			Check(TEXT("MOV-10.Script"), ServerMovedCm >= 100.0, FString::Printf(TEXT("the %s moved the %s body %.1f cm on the server, at least 100 cm expected"), WriteNames[WriteIndex], ModeNames[ModeIndex], ServerMovedCm));
			Check(*FString::Printf(TEXT("MOV-10.%d.%s"), WriteIndex + 1, ModeNames[ModeIndex]), ErrorCm <= ToleranceCm,
				FString::Printf(TEXT("after the server's %s moved it %.1f cm the %s body on the owner is %.3f cm from the server's at the same server frame; tolerance %.1f cm"), WriteNames[WriteIndex], ServerMovedCm, ModeNames[ModeIndex], ErrorCm, ToleranceCm));
		}
	}

	/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
	const int32 PingDependentBodies[] = { Bodies[0].Index, Bodies[1].Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunRestLongerThanCacheLinger(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 51.0);
	Params.bAllowSleep = true;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ true))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const bool bAsleep = Fixture.TickUntil([this, Body]()
	{
		FNetPhysStateRow Row;
		return BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, Row) && Row.bSleeping;
	}, 300);
	if (!Check(TEXT("MOV-02a.Script"), bAsleep, TEXT("the body fell asleep on the server within 300 engine frames")))
	{
		return;
	}

	/** Three times the second the state cache keeps an entry nobody reads. */
	Fixture.TickPhysicsFrames(90);
	const int32 RestEndFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysReceivedMovement ServerMovement;
	Host.GetServerMovement(Body, ServerMovement);
	const int32 GatherAgeFrames = RestEndFrame - ServerMovement.ServerFrame;
	LogValue(TEXT("ServerGatherAgeFramesAtRest"), GatherAgeFrames);
	LogValue(TEXT("ServerMovementFrameAtRest"), ServerMovement.ServerFrame);

	Fixture.ResetStatusSummaries();
	Host.AddBodyImpulse(Body, FNetPhysFixture::ServerWorldIndex, FVector(300.0, 0.0, 0.0));
	const FStateCount AfterWake = CountReceivedStates(Body, 30);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
	LogValue(TEXT("StatesAfterWake"), AfterWake.NumStates);
	LogValue(TEXT("UnstampedStatesAfterWake"), AfterWake.NumUnstamped);

	/** Characterization: the body's actor is polled for replication every frame whether it moves or not, so its cache entry is read every frame and never expires. */
	Check(TEXT("MOV-02a.1"), GatherAgeFrames >= 0 && GatherAgeFrames <= 2 && ServerMovement.ServerFrame > 0,
		FString::Printf(TEXT("after 3 s asleep the server's replicated movement of the body is stamped %d frames back (server frame %d): still gathered from the cache every frame"), GatherAgeFrames, ServerMovement.ServerFrame));
	Check(TEXT("MOV-02a.2"), AfterWake.NumStates > 0 && AfterWake.NumUnstamped == 0 && !Summary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::NoServerFrame),
		FString::Printf(TEXT("of the %d states the owner received in the 30 frames after the wake %d were unstamped (none expected), fallback reasons seen 0x%x"), AfterWake.NumStates, AfterWake.NumUnstamped, Summary.FallbackReasonsSeen));

	Fixture.GetRecorder().AddRowsToHash(RecorderHash, RestEndFrame);
}

FNetPhysFlowMovementMoreSpec::FStateCount FNetPhysFlowMovementMoreSpec::CountReceivedStates(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumEngineFrames)
{
	using namespace UE::NetPhysics::Tests;

	FStateCount Count;
	FNetPhysReceivedMovement Received;
	Fixture.GetHost().GetReceivedMovement(Body, OwnerClient, Received);
	int32 LastServerFrame = Received.ServerFrame;
	for (int32 Frame = 0; Frame < NumEngineFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		if (!Fixture.GetHost().GetReceivedMovement(Body, OwnerClient, Received) || Received.ServerFrame == LastServerFrame)
		{
			continue;
		}
		++Count.NumStates;
		Count.NumUnstamped += Received.ServerFrame == 0 ? 1 : 0;
		Count.MaxFrameGap = (Received.ServerFrame > 0 && LastServerFrame > 0) ? FMath::Max(Count.MaxFrameGap, Received.ServerFrame - LastServerFrame) : Count.MaxFrameGap;
		LastServerFrame = Received.ServerFrame;
	}
	return Count;
}

void FNetPhysFlowMovementMoreSpec::RunGatherPauseLongerThanCacheLinger(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Mode = Modes[ModeIndex];
		Params.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		Params.bEnableGravity = false;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();

	/** One announced teleport first, so the clients hold a sequence other than the zero a new cache entry starts at. */
	for (const FNetPhysBodyId Body : Bodies)
	{
		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow);
		Host.TeleportBody(Body, ServerRow.Position + FVector(100.0, 0.0, 0.0), ServerRow.Rotation, ENetPhysTeleport::TeleportPhysics);
	}
	Fixture.TickPhysicsFrames(60);
	int32 OwnerSeqBefore[UE_ARRAY_COUNT(Modes)];
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysReceivedMovement Received;
		Host.GetReceivedMovement(Bodies[ModeIndex], OwnerClient, Received);
		OwnerSeqBefore[ModeIndex] = Received.TeleportSeq;
		Host.SetBodyReplicatesMovement(Bodies[ModeIndex], false);
	}

	/** The server gathers no movement for three times the second the state cache keeps an entry nobody reads. */
	Fixture.TickPhysicsFrames(90);
	const int32 ResumeFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Fixture.ResetStatusSummaries();
	for (const FNetPhysBodyId Body : Bodies)
	{
		Host.SetBodyReplicatesMovement(Body, true);
	}
	/** Both bodies are polled in the same frames, so the states of the second are counted from the status it leaves behind. */
	const FStateCount AfterResume = CountReceivedStates(Bodies[0], 30);
	Fixture.TickPhysicsFrames(60);
	LogValue(TEXT("StatesAfterResume"), AfterResume.NumStates);
	LogValue(TEXT("UnstampedStatesAfterResume"), AfterResume.NumUnstamped);

	/** Characterization: the first state after the pause misses the cache and carries no server frame. */
	Check(TEXT("MOV-02b.1"), AfterResume.NumUnstamped >= 1, FString::Printf(TEXT("of the %d states the owner received for the PredictiveInterpolation body in the 30 frames after the pause %d were unstamped, at least one expected"), AfterResume.NumStates, AfterResume.NumUnstamped));

	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Bodies[ModeIndex], OwnerClient);
		FNetPhysReceivedMovement Received;
		Host.GetReceivedMovement(Bodies[ModeIndex], OwnerClient, Received);
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[ModeIndex], OwnerClient);
		LogValue(*FString::Printf(TEXT("OwnerSeqBefore.%s"), ModeNames[ModeIndex]), OwnerSeqBefore[ModeIndex]);
		LogValue(*FString::Printf(TEXT("OwnerSeqAfter.%s"), ModeNames[ModeIndex]), Received.TeleportSeq);
		LogValue(*FString::Printf(TEXT("EffectiveModesSeen.%s"), ModeNames[ModeIndex]), Summary.EffectiveModesSeen);
		LogValue(*FString::Printf(TEXT("FallbackReasonsSeen.%s"), ModeNames[ModeIndex]), Summary.FallbackReasonsSeen);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), ModeNames[ModeIndex]), ErrorCm);

		/** Characterization: an unstamped state runs as PredictiveInterpolation whatever the mode. */
		Check(*FString::Printf(TEXT("MOV-02b.2.%s"), ModeNames[ModeIndex]), (Summary.EffectiveModesSeen & FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation)) != 0
			&& (Modes[ModeIndex] != EPhysicsReplicationMode::Resimulation || Summary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::NoServerFrame)),
			FString::Printf(TEXT("after the pause the %s body ran as PredictiveInterpolation on the owner (modes seen 0x%x, fallback reasons seen 0x%x)"), ModeNames[ModeIndex], Summary.EffectiveModesSeen, Summary.FallbackReasonsSeen));

		/** Characterization: the teleport sequence lives on the cache entry and starts again at zero with a new one. */
		Check(*FString::Printf(TEXT("MOV-02b.3.%s"), ModeNames[ModeIndex]), OwnerSeqBefore[ModeIndex] == 1 && Received.TeleportSeq == 0,
			FString::Printf(TEXT("the owner held teleport sequence %d for the %s body before the pause (1 expected) and %d after it (0 expected), with no teleport in between"), OwnerSeqBefore[ModeIndex], ModeNames[ModeIndex], Received.TeleportSeq));

		Check(*FString::Printf(TEXT("MOV-02b.4.%s"), ModeNames[ModeIndex]), ErrorCm <= ToleranceCm, FString::Printf(TEXT("the %s body on the owner is %.3f cm from the server's after the pause; tolerance %.1f cm"), ModeNames[ModeIndex], ErrorCm, ToleranceCm));
	}

	const int32 PingDependentBodies[] = { Bodies[0].Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, ResumeFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunStaleStatesInterpolated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Mode = EPhysicsReplicationMode::PredictiveInterpolation;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** With the server silent the states the case hands the owner are the only ones, so what each does to the body stays visible. */
	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickPhysicsFrames(10);
	FNetPhysReceivedMovement Latest;
	Host.GetReceivedMovement(Body, OwnerClient, Latest);
	if (!Check(TEXT("MOV-05a.Script"), Latest.ServerFrame > 5 && Latest.bRepPhysics, FString::Printf(TEXT("the owner holds a stamped state of the body (server frame %d)"), Latest.ServerFrame)))
	{
		return;
	}
	constexpr double OffsetCm = 300.0;
	constexpr int32 NumFramesPerState = 30;
	FNetPhysReceivedMovement Offset = Latest;
	Offset.Location = Latest.Location + FVector(OffsetCm, 0.0, 0.0);

	Offset.ServerFrame = Latest.ServerFrame - 5;
	Host.SubmitBodyTarget(Body, OwnerClient, Offset);
	Fixture.TickPhysicsFrames(NumFramesPerState);
	const double ErrorAfterOlderCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAfterOlderStateCm"), ErrorAfterOlderCm);
	Check(TEXT("MOV-05a.1"), ErrorAfterOlderCm <= ToleranceCm, FString::Printf(TEXT("a state 5 frames older than the one held, %.0f cm away, left the body %.3f cm from the server's; tolerance %.1f cm"), OffsetCm, ErrorAfterOlderCm, ToleranceCm));

	Offset.ServerFrame = Latest.ServerFrame;
	Host.SubmitBodyTarget(Body, OwnerClient, Offset);
	Fixture.TickPhysicsFrames(NumFramesPerState);
	const double ErrorAfterDuplicateCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAfterDuplicateStateCm"), ErrorAfterDuplicateCm);
	Check(TEXT("MOV-05a.2"), ErrorAfterDuplicateCm <= ToleranceCm, FString::Printf(TEXT("a second state for the frame of the one held, %.0f cm away, left the body %.3f cm from the server's; tolerance %.1f cm"), OffsetCm, ErrorAfterDuplicateCm, ToleranceCm));

	/** The same state one frame newer is taken: what proves the two above reached physics replication and were turned down there. */
	Offset.ServerFrame = Latest.ServerFrame + 1;
	Host.SubmitBodyTarget(Body, OwnerClient, Offset);
	Fixture.TickPhysicsFrames(NumFramesPerState);
	const double ErrorAfterNewerCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAfterNewerStateCm"), ErrorAfterNewerCm);
	Check(TEXT("MOV-05a.3"), ErrorAfterNewerCm >= 0.5 * OffsetCm, FString::Printf(TEXT("a state one frame newer than the one held, %.0f cm away, moved the body %.3f cm from the server's; at least half the way expected"), OffsetCm, ErrorAfterNewerCm));

	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, false);
	Fixture.TickPhysicsFrames(90);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	Check(TEXT("MOV-05a.4"), ErrorAtEndCm <= ToleranceCm, FString::Printf(TEXT("once the server's states arrive again the body is %.3f cm from the server's; tolerance %.1f cm"), ErrorAtEndCm, ToleranceCm));

	const int32 PingDependentBodies[] = { Body.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunStaleStateResimulated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickPhysicsFrames(10);
	FNetPhysReceivedMovement Latest;
	Host.GetReceivedMovement(Body, OwnerClient, Latest);
	if (!Check(TEXT("MOV-05b.Script"), Latest.ServerFrame > 5 && Latest.bRepPhysics, FString::Printf(TEXT("the owner holds a stamped state of the body (server frame %d)"), Latest.ServerFrame)))
	{
		return;
	}
	constexpr double OffsetCm = 300.0;
	FNetPhysReceivedMovement Older = Latest;
	Older.ServerFrame = Latest.ServerFrame - 5;
	Older.Location = Latest.Location + FVector(OffsetCm, 0.0, 0.0);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Host.SubmitBodyTarget(Body, OwnerClient, Older);
	Fixture.TickPhysicsFrames(30);

	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const double ErrorAfterOlderCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsAfterOlderState"), NumResims);
	LogValue(TEXT("ResimStartAfterOlderFrame"), NumResims > 0 ? Resim.StartServerFrame - Older.ServerFrame : -1000);
	LogValue(TEXT("OwnerErrorAfterOlderStateCm"), ErrorAfterOlderCm);

	/** Characterization: a Resimulation target is consumed by the step that compares it, so nothing is held to tell an older state from a newer one: it is written to rewind data, compared and resimulated from. The newer states already stored for the frames after it put the body back within the same resimulation. */
	Check(TEXT("MOV-05b.1"), NumResims == 1 && Resim.StartServerFrame == Older.ServerFrame && ErrorAfterOlderCm <= ToleranceCm,
		FString::Printf(TEXT("a state 5 frames older than the last one received, %.0f cm away, made the owner resimulate %d times (once expected) from %d frames after that state's frame (0 expected) and left the body %.3f cm from the server's; tolerance %.1f cm"),
			OffsetCm, NumResims, NumResims > 0 ? Resim.StartServerFrame - Older.ServerFrame : -1000, ErrorAfterOlderCm, ToleranceCm));

	Fixture.SetDropPackets(FNetPhysFixture::ServerWorldIndex, false);
	Fixture.TickPhysicsFrames(90);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	LogValue(TEXT("ResimsInAll"), Recorder.NumResims(OwnerWorld) - NumResimsBefore);
	Check(TEXT("MOV-05b.2"), ErrorAtEndCm <= ToleranceCm, FString::Printf(TEXT("once the server's states arrive again the body is %.3f cm from the server's; tolerance %.1f cm"), ErrorAtEndCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunLowUpdateFrequency(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 BodyIndex = 0; BodyIndex < 2; ++BodyIndex)
	{
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Location = FVector(0.0, 600.0 * BodyIndex, 300.0);
		Params.bEnableGravity = false;
		Params.NetUpdateFrequency = 10.0f;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	const FNetPhysBodyId RestingBody = Bodies[0];
	const FNetPhysBodyId PushedBody = Bodies[1];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	const FStateCount Received = CountReceivedStates(RestingBody, 60);
	LogValue(TEXT("StatesIn60Frames"), Received.NumStates);
	LogValue(TEXT("MaxFrameGap"), Received.MaxFrameGap);
	Check(TEXT("MOV-06.1"), Received.NumStates >= 18 && Received.NumStates <= 22 && Received.MaxFrameGap == 3,
		FString::Printf(TEXT("at 10 Hz and 30 steps a second the owner received %d states in 60 frames (20 expected, give or take 2), at most %d server frames apart (3 expected)"), Received.NumStates, Received.MaxFrameGap));

	/** A push every world applies the same: with states three frames apart, the frames in between hold targets interpolated from their neighbours. */
	const int32 PushStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	FNetPhysScriptedForce Push;
	Push.BodyIndex = PushedBody.Index;
	Push.Acceleration = FVector(300.0, 0.0, 0.0);
	Push.StartServerFrame = PushStartFrame;
	Push.EndServerFrame = PushStartFrame + 30;
	Fixture.GetRecorder().AddScriptedForce(Push);
	const int32 NumResimsBeforePush = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(180);
	const int32 NumResimsForPush = Recorder.NumResims(OwnerWorld) - NumResimsBeforePush;
	const double PushedErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, PushedBody, OwnerClient);
	FNetPhysStateRow PushedRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, PushedBody, PushedRow);
	LogValue(TEXT("ResimsForPush"), NumResimsForPush);
	LogValue(TEXT("PushedErrorCm"), PushedErrorCm);
	Check(TEXT("MOV-06.Script"), PushedRow.Position.X >= 100.0, FString::Printf(TEXT("the push moved the body %.1f cm on the server, at least 100 cm expected"), PushedRow.Position.X));
	Check(TEXT("MOV-06.2"), NumResimsForPush == 0 && PushedErrorCm <= ToleranceCm,
		FString::Printf(TEXT("a body every world pushes the same resimulated %d times on the owner (none expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumResimsForPush, PushedErrorCm, ToleranceCm));

	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsBeforeDisplace = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(RestingBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsForDisplace = Recorder.NumResims(OwnerWorld) - NumResimsBeforeDisplace;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBeforeDisplace);
	const int32 StartAfterDisplace = NumResimsForDisplace > 0 ? Resim.StartServerFrame - DisplaceFrame : -1000;
	const double RestingErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, RestingBody, OwnerClient);
	LogValue(TEXT("ResimsForDisplace"), NumResimsForDisplace);
	LogValue(TEXT("ResimStartAfterDisplaceFrames"), StartAfterDisplace);
	LogValue(TEXT("RestingErrorCm"), RestingErrorCm);
	Check(TEXT("MOV-06.3"), NumResimsForDisplace == 1 && StartAfterDisplace >= 0 && StartAfterDisplace <= 3 && RestingErrorCm <= ToleranceCm,
		FString::Printf(TEXT("a body moved %.0f cm on the owner made it resimulate %d times (once expected) from %d frames after the moved frame (0 to 3 expected: the first state at or after it) and ends %.3f cm from the server's; tolerance %.1f cm"),
			DisplacementCm, NumResimsForDisplace, StartAfterDisplace, RestingErrorCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunMovementReplicationOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode Mode, bool bJudgeStatus, bool bJudgeCorrection)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Mode = Mode;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Host.SetBodyReplicatesMovement(Body, false);
	Fixture.TickPhysicsFrames(30);
	FNetPhysBodyStatus Status;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, Status);
	LogValue(TEXT("OwnerHasTargetWhileOff"), (bHasStatus && Status.bHasReplicationTarget) ? 1 : 0);
	if (bJudgeStatus)
	{
		Check(*FString::Printf(TEXT("%s.1"), CaseId), bHasStatus && !Status.bHasReplicationTarget,
			FString::Printf(TEXT("30 frames after the server stopped replicating the body's movement the owner reports no replication target for it (target %d, result %d)"), Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));
	}

	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsWhileOff = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorWhileOffCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsWhileOff"), NumResimsWhileOff);
	LogValue(TEXT("OwnerErrorWhileOffCm"), ErrorWhileOffCm);
	if (bJudgeCorrection)
	{
		Check(*FString::Printf(TEXT("%s.2"), CaseId), NumResimsWhileOff == 0 && FMath::Abs(ErrorWhileOffCm - DisplacementCm) <= ToleranceCm,
			FString::Printf(TEXT("with movement replication off nothing corrects the body moved %.0f cm on the owner: %d resimulations (none expected), %.3f cm from the server's"), DisplacementCm, NumResimsWhileOff, ErrorWhileOffCm));
	}

	Host.SetBodyReplicatesMovement(Body, true);
	Fixture.TickPhysicsFrames(90);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	if (bJudgeCorrection)
	{
		Check(*FString::Printf(TEXT("%s.3"), CaseId), ErrorAtEndCm <= ToleranceCm, FString::Printf(TEXT("with movement replication on again the body is %.3f cm from the server's; tolerance %.1f cm"), ErrorAtEndCm, ToleranceCm));
	}

	/** The first state after the pause carries no server frame and runs as PredictiveInterpolation, which corrects by the measured ping: the client rows differ between runs in every mode. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunPhysicsOff(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Host.SetBodySimulatePhysics(Body, FNetPhysFixture::ServerWorldIndex, false);
	Fixture.TickPhysicsFrames(60);
	FNetPhysStateRow OwnerRow;
	const bool bOwnerKinematic = BodyProbes::FindLatestState(Fixture, OwnerWorld, Body, OwnerRow) && OwnerRow.bKinematic;
	Check(TEXT("MOV-07c.1"), bOwnerKinematic, FString::Printf(TEXT("60 frames after the server turned the body's physics off the owner's copy is kinematic too (%d)"), bOwnerKinematic ? 1 : 0));

	FNetPhysBodyStatus Status;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, Status);
	Check(TEXT("MOV-07c.2"), bHasStatus && !Status.bHasReplicationTarget,
		FString::Printf(TEXT("the owner reports no replication target for the body any more (target %d, result %d)"), Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));

	FNetPhysStateRow ServerRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow);
	Host.TeleportBody(Body, ServerRow.Position + FVector(100.0, 0.0, 0.0), ServerRow.Rotation, ENetPhysTeleport::Unflagged);
	Fixture.TickPhysicsFrames(60);
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorAfterMoveCm"), ErrorCm);
	Check(TEXT("MOV-07c.3"), ErrorCm <= ToleranceCm, FString::Printf(TEXT("the kinematic body moved 100 cm on the server is %.3f cm from the server's on the owner; tolerance %.1f cm"), ErrorCm, ToleranceCm));

	Host.SetBodySimulatePhysics(Body, FNetPhysFixture::ServerWorldIndex, true);
	Fixture.TickPhysicsFrames(60);
	const bool bOwnerSimulatesAgain = BodyProbes::FindLatestState(Fixture, OwnerWorld, Body, OwnerRow) && !OwnerRow.bKinematic;
	const bool bHasStatusAgain = Host.GetStatus(Body, OwnerClient, Status) && Status.bHasReplicationTarget;
	Check(TEXT("MOV-07c.4"), bOwnerSimulatesAgain && bHasStatusAgain, FString::Printf(TEXT("with physics on again on the server the owner's copy simulates (%d) and has a replication target (%d)"), bOwnerSimulatesAgain ? 1 : 0, bHasStatusAgain ? 1 : 0));

	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunReplicationSkipped(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Mode = Modes[ModeIndex];
		Params.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		Params.bEnableGravity = false;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Fixture.GetSettings().SetInt(TEXT("p.SkipPhysicsReplication"), 1);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	for (const FNetPhysBodyId Body : Bodies)
	{
		Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	}
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsWhileSkipped = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[ModeIndex], OwnerClient);
		FNetPhysBodyStatus Status;
		Host.GetStatus(Bodies[ModeIndex], OwnerClient, Status);
		LogValue(*FString::Printf(TEXT("OwnerErrorWhileSkippedCm.%s"), ModeNames[ModeIndex]), ErrorCm);
		LogValue(*FString::Printf(TEXT("ResultWhileSkipped.%s"), ModeNames[ModeIndex]), static_cast<int32>(Status.LastResult));
		LogValue(*FString::Printf(TEXT("HasTargetWhileSkipped.%s"), ModeNames[ModeIndex]), Status.bHasReplicationTarget ? 1 : 0);
		Check(*FString::Printf(TEXT("MOV-07d.1.%s"), ModeNames[ModeIndex]), NumResimsWhileSkipped == 0 && FMath::Abs(ErrorCm - DisplacementCm) <= ToleranceCm,
			FString::Printf(TEXT("with replication skipped nothing corrects the %s body moved %.0f cm on the owner: %d resimulations (none expected), %.3f cm from the server's"), ModeNames[ModeIndex], DisplacementCm, NumResimsWhileSkipped, ErrorCm));
	}

	FNetPhysBodyStatus InterpolatedStatus;
	Host.GetStatus(Bodies[0], OwnerClient, InterpolatedStatus);
	Check(TEXT("MOV-07d.2"), InterpolatedStatus.bHasReplicationTarget && InterpolatedStatus.LastResult == EPhysicsReplicationTargetResult::SkippedByConsoleVariable,
		FString::Printf(TEXT("the PredictiveInterpolation body's held target reads SkippedByConsoleVariable on the owner (target %d, result %d)"), InterpolatedStatus.bHasReplicationTarget ? 1 : 0, static_cast<int32>(InterpolatedStatus.LastResult)));

	/** Setting the mode drops the body's target; the request has to reach the physics thread although replication is skipped. */
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		Host.SetBodyMode(Bodies[ModeIndex], OwnerWorld, Modes[ModeIndex]);
	}
	Fixture.TickPhysicsFrames(10);
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyStatus Status;
		const bool bHasStatus = Host.GetStatus(Bodies[ModeIndex], OwnerClient, Status);
		Check(*FString::Printf(TEXT("MOV-07d.3.%s"), ModeNames[ModeIndex]), bHasStatus && !Status.bHasReplicationTarget,
			FString::Printf(TEXT("a removal of the %s body's target made while replication is skipped reached the physics thread: the owner reports no target (target %d, result %d)"), ModeNames[ModeIndex], Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));
	}

	Fixture.GetSettings().SetInt(TEXT("p.SkipPhysicsReplication"), 0);
	Fixture.TickPhysicsFrames(90);
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Bodies[ModeIndex], OwnerClient);
		LogValue(*FString::Printf(TEXT("OwnerErrorAtEndCm.%s"), ModeNames[ModeIndex]), ErrorCm);
		Check(*FString::Printf(TEXT("MOV-07d.4.%s"), ModeNames[ModeIndex]), ErrorCm <= ToleranceCm, FString::Printf(TEXT("with replication no longer skipped the %s body is %.3f cm from the server's; tolerance %.1f cm"), ModeNames[ModeIndex], ErrorCm, ToleranceCm));
	}

	const int32 PingDependentBodies[] = { Bodies[0].Index };
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunDormancy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, EPhysicsReplicationMode Mode)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Mode = Mode;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Host.SetBodyDormant(Body, true);
	Fixture.TickPhysicsFrames(30);
	FNetPhysReceivedMovement ReceivedBefore;
	Host.GetReceivedMovement(Body, OwnerClient, ReceivedBefore);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	const int32 NumResimsBeforeDormant = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsWhileDormant = Recorder.NumResims(OwnerWorld) - NumResimsBeforeDormant;
	FNetPhysReceivedMovement ReceivedAfter;
	Host.GetReceivedMovement(Body, OwnerClient, ReceivedAfter);
	const double ErrorWhileDormantCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("OwnerErrorWhileDormantCm"), ErrorWhileDormantCm);
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), ReceivedAfter.ServerFrame == ReceivedBefore.ServerFrame,
		FString::Printf(TEXT("no state of the dormant body reached the owner in 90 frames (last received server frame %d before, %d after)"), ReceivedBefore.ServerFrame, ReceivedAfter.ServerFrame));
	Check(*FString::Printf(TEXT("%s.1"), CaseId), NumResimsWhileDormant == 0 && FMath::Abs(ErrorWhileDormantCm - DisplacementCm) <= ToleranceCm,
		FString::Printf(TEXT("while the body is dormant it runs locally on the owner: moved %.0f cm there it is %.3f cm from the server's after 90 frames, %d resimulations (none expected)"), DisplacementCm, ErrorWhileDormantCm, NumResimsWhileDormant));

	Fixture.ResetStatusSummaries();
	const int32 WakeOwnerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsBeforeWake = Recorder.NumResims(OwnerWorld);
	Host.SetBodyDormant(Body, false);
	Fixture.TickPhysicsFrames(120);
	const double ErrorAfterWakeCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
	const double MaxStepCm = BodyProbes::MeasureMaxStepCm(Fixture, OwnerWorld, Body, WakeOwnerFrame, WakeOwnerFrame + 110);
	LogValue(TEXT("ResimsAfterWake"), Recorder.NumResims(OwnerWorld) - NumResimsBeforeWake);
	LogValue(TEXT("OwnerErrorAfterWakeCm"), ErrorAfterWakeCm);
	LogValue(TEXT("MaxStepAfterWakeCm"), MaxStepCm);
	LogValue(TEXT("EffectiveModesSeenAfterWake"), Summary.EffectiveModesSeen);
	LogValue(TEXT("FallbackReasonsSeenAfterWake"), Summary.FallbackReasonsSeen);
	LogValue(TEXT("ResultsSeenAfterWake"), Summary.ResultsSeen);
	Check(*FString::Printf(TEXT("%s.2"), CaseId), ErrorAfterWakeCm <= ToleranceCm, FString::Printf(TEXT("120 frames after the wake the body on the owner is %.3f cm from the server's; tolerance %.1f cm"), ErrorAfterWakeCm, ToleranceCm));
	Check(*FString::Printf(TEXT("%s.3"), CaseId), Summary.Last.bHasReplicationTarget && Summary.Last.LastResult == EPhysicsReplicationTargetResult::Applied && Summary.Last.EffectiveMode == Mode,
		FString::Printf(TEXT("the body's status on the owner ends as a target applied in its own mode (target %d, mode %d, result %d)"), Summary.Last.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Summary.Last.EffectiveMode), static_cast<int32>(Summary.Last.LastResult)));
	Check(*FString::Printf(TEXT("%s.4"), CaseId), MaxStepCm <= DisplacementCm + ToleranceCm,
		FString::Printf(TEXT("on the wake the body moved at most %.3f cm in one step on the owner; no more than the %.0f cm it was off expected"), MaxStepCm, DisplacementCm));

	/** The first state after the pause carries no server frame and runs as PredictiveInterpolation, which corrects by the measured ping: the client rows differ between runs in every mode. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowMovementMoreSpec::RunServerWritesOnPredictedPawn(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bWriteVelocity)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner did not control its pawn after 120 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 WriteStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	FNetPhysStateRow ServerStartRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Pawn, ServerStartRow);

	/** Two seconds of a write the owner knows nothing of: a push stronger than the floor's friction, or a velocity. */
	constexpr int32 NumWriteFrames = 60;
	for (int32 Frame = 0; Frame < NumWriteFrames; ++Frame)
	{
		if (bWriteVelocity)
		{
			Host.SetBodyLinearVelocity(Pawn, FNetPhysFixture::ServerWorldIndex, FVector(150.0, 0.0, 0.0));
		}
		else
		{
			Host.AddBodyForce(Pawn, FNetPhysFixture::ServerWorldIndex, FVector(1500.0, 0.0, 0.0));
		}
		Fixture.TickFrames(1);
	}
	const int32 NumResimsWhileWriting = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	FNetPhysStateRow ServerEndRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Pawn, ServerEndRow);
	const double ServerMovedCm = FVector::Dist(ServerEndRow.Position, ServerStartRow.Position);
	LogValue(TEXT("ServerMovedCm"), ServerMovedCm);
	LogValue(TEXT("ResimsWhileWriting"), NumResimsWhileWriting);
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), ServerMovedCm >= 100.0, FString::Printf(TEXT("the server's writes moved the pawn %.1f cm, at least 100 cm expected"), ServerMovedCm));
	const int32 MaxResimsWhileWriting = bWriteVelocity ? MaxResimsWhileServerWritesVelocity : MaxResimsWhileServerWritesForce;
	Check(*FString::Printf(TEXT("%s.1"), CaseId), NumResimsWhileWriting >= 1 && NumResimsWhileWriting <= MaxResimsWhileWriting,
		FString::Printf(TEXT("the owner resimulated %d times in the %d frames the server wrote; at least once and at most %d expected"), NumResimsWhileWriting, NumWriteFrames, MaxResimsWhileWriting));

	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsBeforeQuiet = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsWhenQuiet = Recorder.NumResims(OwnerWorld) - NumResimsBeforeQuiet;
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Pawn, OwnerClient);
	LogValue(TEXT("ResimsWhenQuiet"), NumResimsWhenQuiet);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(*FString::Printf(TEXT("%s.2"), CaseId), NumResimsWhenQuiet == 0, FString::Printf(TEXT("from 2 s after the writes stopped the owner resimulated %d times in 2 s (none expected)"), NumResimsWhenQuiet));
	if (RestRule::IsJudgedHere(CaseId))
	{
		Check(*FString::Printf(TEXT("%s.3"), CaseId), ErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("4 s after the writes stopped the pawn rests %.3f cm from the server's on the owner; within %.1f cm expected"), ErrorCm, RestRule::RestCm));
	}

	Recorder.AddRowsToHash(RecorderHash, WriteStartFrame);
}

void FNetPhysFlowMovementMoreSpec::RunPawnWithoutOwnerPhysics(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner did not control its pawn after 120 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	/** The flag off on the owner, then the mode set again there, which drops the target and the status the pawn had so far. */
	Host.SetBodyReplicatePhysicsToAutonomousProxy(Pawn, OwnerWorld, false);
	Host.SetBodyMode(Pawn, OwnerWorld, EPhysicsReplicationMode::Resimulation);
	Fixture.TickPhysicsFrames(10);
	Fixture.ResetStatusSummaries();
	Fixture.TickPhysicsFrames(60);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Pawn, OwnerClient);

	/** Characterization: with the flag off the owner's own pawn gets no physics target and its status stays unset. */
	Check(TEXT("MOV-13a.1"), Summary.NumPolls > 0 && Summary.NumPollsWithTarget == 0,
		FString::Printf(TEXT("the pawn had a replication target on the owner on %d of %d frames, none expected"), Summary.NumPollsWithTarget, Summary.NumPolls));

	const FNetPhysBodyStatusSummary ObserverSummary = Fixture.GetStatusSummary(Pawn, ObserverClient);
	Check(TEXT("MOV-13a.2"), ObserverSummary.NumPolls > 0 && ObserverSummary.NumPollsWithTarget == ObserverSummary.NumPolls,
		FString::Printf(TEXT("the pawn had a replication target on the observer on %d of %d frames, all expected"), ObserverSummary.NumPollsWithTarget, ObserverSummary.NumPolls));

	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Pawn, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Pawn, OwnerClient);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);

	/** Characterization: nothing but a compare of the pawn's own state data could correct it now, and the test pawn's state has none. */
	Check(TEXT("MOV-13a.3"), NumResims == 0 && FMath::Abs(ErrorCm - DisplacementCm) <= ToleranceCm,
		FString::Printf(TEXT("the pawn moved %.0f cm on the owner is %.3f cm from the server's after 90 frames and %d resimulations: not corrected"), DisplacementCm, ErrorCm, NumResims));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunOwnedBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeToggleStatus)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const TCHAR* CaseId = bJudgeToggleStatus ? TEXT("MOV-13c") : TEXT("MOV-13b");

	Host.SetBodyOwner(Body, OwnerClient);
	Host.SetBodyAutonomousProxy(Body, true);
	const bool bOwned = Fixture.TickUntil([this, Body]() { return Fixture.GetHost().IsBodyAutonomousProxy(Body, OwnerClient); }, 120);
	if (!Check(*FString::Printf(TEXT("%s.Script"), CaseId), bOwned && !Host.IsBodyAutonomousProxy(Body, ObserverClient), TEXT("the owner holds the body as its autonomous proxy and the observer does not")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(30);

	int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsOwned = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorOwnedCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsOwned"), NumResimsOwned);
	LogValue(TEXT("OwnerErrorOwnedCm"), ErrorOwnedCm);
	if (!bJudgeToggleStatus)
	{
		Check(TEXT("MOV-13b.1"), NumResimsOwned == 1 && ErrorOwnedCm <= ToleranceCm,
			FString::Printf(TEXT("with the flag on, the body its owner moved %.0f cm is corrected: %d resimulations (one expected), %.3f cm from the server's; tolerance %.1f cm"), DisplacementCm, NumResimsOwned, ErrorOwnedCm, ToleranceCm));
	}

	Host.SetBodyReplicatePhysicsToAutonomousProxy(Body, OwnerWorld, false);
	Fixture.TickPhysicsFrames(30);
	FNetPhysBodyStatus Status;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, Status);
	LogValue(TEXT("OwnerHasTargetAfterToggle"), (bHasStatus && Status.bHasReplicationTarget) ? 1 : 0);
	if (bJudgeToggleStatus)
	{
		Check(TEXT("MOV-13c.1"), bHasStatus && !Status.bHasReplicationTarget,
			FString::Printf(TEXT("30 frames after the flag was turned off on the owner it reports no replication target for the body (target %d, result %d)"), Status.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Status.LastResult)));
	}

	NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsOff = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorOffCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsFlagOff"), NumResimsOff);
	LogValue(TEXT("OwnerErrorFlagOffCm"), ErrorOffCm);
	if (!bJudgeToggleStatus)
	{
		Check(TEXT("MOV-13b.2"), NumResimsOff == 0 && FMath::Abs(ErrorOffCm - DisplacementCm) <= ToleranceCm,
			FString::Printf(TEXT("with the flag off, the body its owner moved %.0f cm is not corrected: %d resimulations (none expected), %.3f cm from the server's"), DisplacementCm, NumResimsOff, ErrorOffCm));
	}

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunAttachedBodies(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bJudgeWeldedPair)
{
	using namespace UE::NetPhysics::Tests;

	/** A parent, a child that touches it and is welded to it, and a child attached to it a body width away without a weld. */
	const TCHAR* Names[] = { TEXT("Parent"), TEXT("WeldedChild"), TEXT("AttachedChild") };
	const FVector Locations[] = { FVector(0.0, 0.0, 300.0), FVector(0.0, 100.0, 300.0), FVector(0.0, -200.0, 300.0) };
	TArray<FNetPhysBodyParams> BodyParams;
	for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Names); ++BodyIndex)
	{
		FNetPhysBodyParams& Params = BodyParams.AddDefaulted_GetRef();
		Params.Location = Locations[BodyIndex];
		Params.bEnableGravity = false;
		Params.LinearDamping = 2.0f;
		Params.AngularDamping = 2.0f;
	}
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), BodyParams, Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	Host.AttachBody(Bodies[1], Bodies[0], /*bWeld*/ true);
	Host.AttachBody(Bodies[2], Bodies[0], /*bWeld*/ false);
	Fixture.TickPhysicsFrames(60);

	bool bServerRepPhysics[UE_ARRAY_COUNT(Names)];
	bool bOwnerHasTarget[UE_ARRAY_COUNT(Names)];
	bool bOwnerHasPhysicsObject[UE_ARRAY_COUNT(Names)];
	FVector ServerStart[UE_ARRAY_COUNT(Names)];
	for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Names); ++BodyIndex)
	{
		FNetPhysReceivedMovement ServerMovement;
		Host.GetServerMovement(Bodies[BodyIndex], ServerMovement);
		FNetPhysBodyStatus Status;
		bServerRepPhysics[BodyIndex] = ServerMovement.bRepPhysics;
		bOwnerHasTarget[BodyIndex] = Host.GetStatus(Bodies[BodyIndex], OwnerClient, Status) && Status.bHasReplicationTarget;
		bOwnerHasPhysicsObject[BodyIndex] = Host.GetPhysicsObject(Bodies[BodyIndex], OwnerWorld) != nullptr;
		FQuat Rotation;
		BodyProbes::GetBodyPose(Fixture, Bodies[BodyIndex], FNetPhysFixture::ServerWorldIndex, ServerStart[BodyIndex], Rotation);
		LogValue(*FString::Printf(TEXT("ServerRepPhysics.%s"), Names[BodyIndex]), bServerRepPhysics[BodyIndex] ? 1 : 0);
		LogValue(*FString::Printf(TEXT("ServerHasPhysicsObject.%s"), Names[BodyIndex]), Host.GetPhysicsObject(Bodies[BodyIndex], FNetPhysFixture::ServerWorldIndex) != nullptr ? 1 : 0);
		LogValue(*FString::Printf(TEXT("OwnerHasTarget.%s"), Names[BodyIndex]), bOwnerHasTarget[BodyIndex] ? 1 : 0);
		LogValue(*FString::Printf(TEXT("OwnerHasPhysicsObject.%s"), Names[BodyIndex]), bOwnerHasPhysicsObject[BodyIndex] ? 1 : 0);
	}

	if (!bJudgeWeldedPair)
	{
		/** Characterization: a welded root stops replicating as physics; the parent and a child attached without a weld go on. */
		Check(TEXT("MOV-08.1"), bServerRepPhysics[0] && !bServerRepPhysics[1] && bServerRepPhysics[2],
			FString::Printf(TEXT("the server replicates as physics: the parent %d (1 expected), the welded child %d (0 expected), the child attached without a weld %d (1 expected)"), bServerRepPhysics[0] ? 1 : 0, bServerRepPhysics[1] ? 1 : 0, bServerRepPhysics[2] ? 1 : 0));

		/** Characterization: on the client the welded child has no target and keeps a physics body of its own, which the weld on the server merged into the parent's. */
		Check(TEXT("MOV-08.2"), bOwnerHasTarget[0] && !bOwnerHasTarget[1] && bOwnerHasTarget[2] && bOwnerHasPhysicsObject[1],
			FString::Printf(TEXT("on the owner a replication target: the parent %d (1 expected), the welded child %d (0 expected), the child attached without a weld %d (1 expected); the welded child has a physics body of its own there (%d, 1 expected)"),
				bOwnerHasTarget[0] ? 1 : 0, bOwnerHasTarget[1] ? 1 : 0, bOwnerHasTarget[2] ? 1 : 0, bOwnerHasPhysicsObject[1] ? 1 : 0));
	}

	Host.AddBodyImpulse(Bodies[0], FNetPhysFixture::ServerWorldIndex, FVector(0.0, 0.0, 300.0));
	Fixture.TickPhysicsFrames(180);

	double OwnerOffsetCm[UE_ARRAY_COUNT(Names)];
	double ServerMovedCm[UE_ARRAY_COUNT(Names)];
	for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Names); ++BodyIndex)
	{
		FVector ServerLocation = FVector::ZeroVector;
		FVector OwnerLocation = FVector::ZeroVector;
		FQuat Rotation;
		const bool bHasBoth = BodyProbes::GetBodyPose(Fixture, Bodies[BodyIndex], FNetPhysFixture::ServerWorldIndex, ServerLocation, Rotation) && BodyProbes::GetBodyPose(Fixture, Bodies[BodyIndex], OwnerWorld, OwnerLocation, Rotation);
		OwnerOffsetCm[BodyIndex] = bHasBoth ? FVector::Dist(ServerLocation, OwnerLocation) : TNumericLimits<double>::Max();
		ServerMovedCm[BodyIndex] = FVector::Dist(ServerLocation, ServerStart[BodyIndex]);
		LogValue(*FString::Printf(TEXT("ServerMovedCm.%s"), Names[BodyIndex]), ServerMovedCm[BodyIndex]);
		LogValue(*FString::Printf(TEXT("OwnerOffsetCm.%s"), Names[BodyIndex]), OwnerOffsetCm[BodyIndex]);
		LogValue(*FString::Printf(TEXT("OwnerOffsetX.%s"), Names[BodyIndex]), OwnerLocation.X - ServerLocation.X);
		LogValue(*FString::Printf(TEXT("OwnerOffsetY.%s"), Names[BodyIndex]), OwnerLocation.Y - ServerLocation.Y);
		LogValue(*FString::Printf(TEXT("OwnerOffsetZ.%s"), Names[BodyIndex]), OwnerLocation.Z - ServerLocation.Z);
	}
	const TCHAR* CaseId = bJudgeWeldedPair ? TEXT("MOV-08b") : TEXT("MOV-08");
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), ServerMovedCm[0] >= 50.0 && ServerMovedCm[1] >= 50.0, FString::Printf(TEXT("the impulse on the parent moved it %.1f cm and the welded child %.1f cm on the server, at least 50 cm each expected"), ServerMovedCm[0], ServerMovedCm[1]));

	if (bJudgeWeldedPair)
	{
		Check(TEXT("MOV-08b.1"), OwnerOffsetCm[0] <= ToleranceCm && OwnerOffsetCm[1] <= ToleranceCm,
			FString::Printf(TEXT("at rest again the parent is %.3f cm and the welded child %.3f cm from the server's on the owner; tolerance %.1f cm"), OwnerOffsetCm[0], OwnerOffsetCm[1], ToleranceCm));
	}
	else
	{
		/** Characterization: a simulated child attached without a weld does not follow its parent on the server, and replicates as a body of its own. */
		Check(TEXT("MOV-08.3"), ServerMovedCm[2] <= 1.0 && OwnerOffsetCm[2] <= ToleranceCm,
			FString::Printf(TEXT("the child attached without a weld moved %.3f cm on the server while its parent moved %.1f cm (no move expected), and is %.3f cm from the server's on the owner; tolerance %.1f cm"), ServerMovedCm[2], ServerMovedCm[0], OwnerOffsetCm[2], ToleranceCm));
	}

	RecorderHash.Add(bServerRepPhysics[0] ? 1 : 0);
	RecorderHash.Add(bServerRepPhysics[1] ? 1 : 0);
	RecorderHash.Add(bServerRepPhysics[2] ? 1 : 0);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunRelevancy(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysBodyParams Params;
	Params.Location = FVector(0.0, 0.0, 300.0);
	Params.bEnableGravity = false;
	Params.bAlwaysRelevant = false;
	TArray<FNetPhysBodyId> Bodies;
	if (!StartBodies(MakeFixtureOptions(Context), MakeArrayView(&Params, 1), Bodies, /*bWithFloor*/ false))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	FVector NearLocation = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Body, FNetPhysFixture::ServerWorldIndex, NearLocation, Rotation);
	const FVector FarLocation = NearLocation + FVector(20.0 * Host.GetBodyRelevancyDistance(), 0.0, 0.0);

	Host.TeleportBody(Body, FarLocation, Rotation, ENetPhysTeleport::TeleportPhysics);
	const int32 FrameBeforeLoss = Fixture.GetEngineFrame();
	const bool bLost = Fixture.TickUntil([this, Body, OwnerWorld, ObserverWorld]() { return !Fixture.GetHost().DoesBodyExist(Body, OwnerWorld) && !Fixture.GetHost().DoesBodyExist(Body, ObserverWorld); }, 300);
	LogValue(TEXT("FramesUntilLost"), Fixture.GetEngineFrame() - FrameBeforeLoss);
	if (!Check(TEXT("MOV-09a.1"), bLost, TEXT("300 frames after the body left their range neither client has a copy of it")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	Host.TeleportBody(Body, NearLocation, Rotation, ENetPhysTeleport::TeleportPhysics);
	const int32 FrameBeforeRegain = Fixture.GetEngineFrame();
	const bool bRegained = Fixture.TickUntil([this, Body, OwnerWorld, ObserverWorld]() { return Fixture.GetHost().GetPhysicsObject(Body, OwnerWorld) != nullptr && Fixture.GetHost().GetPhysicsObject(Body, ObserverWorld) != nullptr; }, 300);
	LogValue(TEXT("FramesUntilRegained"), Fixture.GetEngineFrame() - FrameBeforeRegain);
	if (!Check(TEXT("MOV-09a.2"), bRegained, TEXT("300 frames after the body came back into range both clients have a copy of it again")))
	{
		return;
	}

	Fixture.ResetStatusSummaries();
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.TickPhysicsFrames(120);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
	LogValue(TEXT("OwnerResimsAfterRegain"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("EffectiveModesSeenAfterRegain"), Summary.EffectiveModesSeen);
	LogValue(TEXT("FallbackReasonsSeenAfterRegain"), Summary.FallbackReasonsSeen);
	Check(TEXT("MOV-09a.3"), OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
		FString::Printf(TEXT("120 frames after it came back the body is %.3f cm from the server's on the owner and %.3f cm on the observer; tolerance %.1f cm"), OwnerErrorCm, ObserverErrorCm, ToleranceCm));
	Check(TEXT("MOV-09a.4"), Summary.Last.bHasReplicationTarget && Summary.Last.LastResult == EPhysicsReplicationTargetResult::Applied && Summary.Last.EffectiveMode == EPhysicsReplicationMode::Resimulation && NumResims <= 1,
		FString::Printf(TEXT("the body's status on the owner ends as a Resimulation target applied (target %d, mode %d, result %d) after %d resimulations (at most one expected)"),
			Summary.Last.bHasReplicationTarget ? 1 : 0, static_cast<int32>(Summary.Last.EffectiveMode), static_cast<int32>(Summary.Last.LastResult), NumResims));

	RecorderHash.Add(bLost ? 1 : 0);
	RecorderHash.Add(bRegained ? 1 : 0);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame);
}

void FNetPhysFlowMovementMoreSpec::RunPawnWithoutNetworkPhysics(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	PawnParams.OwnerClient = OwnerClient;
	PawnParams.Component = ENetPhysPawnComponent::None;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	if (!Check(TEXT("MOV-13d.Script"), Pawn.IsValid(), TEXT("the host spawned a pawn without a network physics component")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const bool bOwned = Fixture.TickUntil([this, Pawn, OwnerWorld]() { return Fixture.GetHost().GetPawnStatus(Pawn, OwnerWorld).LocalRole == ROLE_AutonomousProxy; }, 120);
	const FNetPhysPawnStatus PawnStatus = Host.GetPawnStatus(Pawn, OwnerWorld);
	if (!Check(TEXT("MOV-13d.Script"), bOwned && !PawnStatus.bHasComponent, FString::Printf(TEXT("the owner holds the pawn as its autonomous proxy (%d) and the pawn has no network physics component there (%d)"), bOwned ? 1 : 0, PawnStatus.bHasComponent ? 1 : 0)))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysBodyStatus Status;
	const bool bHasTarget = Host.GetStatus(Pawn, OwnerClient, Status) && Status.bHasReplicationTarget;
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Pawn, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(90);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Pawn, OwnerClient);
	LogValue(TEXT("OwnerHasTarget"), bHasTarget ? 1 : 0);
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("MOV-13d.1"), bHasTarget && NumResims >= 1 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the owner has a replication target for its pawn (%d) and the pawn it moved %.0f cm is corrected: %d resimulations (at least one expected), %.3f cm from the server's; tolerance %.1f cm"), bHasTarget ? 1 : 0, DisplacementCm, NumResims, ErrorCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
