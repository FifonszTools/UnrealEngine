// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFlowBodyProbes.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Teleport: how a move of a body on the server reaches the clients, announced as a teleport or not. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTeleportSpec, "Flow.Teleport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** What one body did on the server and on the owner around a move along X on the server. */
	struct FMovedBody
	{
		UE::NetPhysics::Tests::FNetPhysBodyId Body;
		const TCHAR* ModeName = TEXT("");
		int32 ServerSeqBefore = 0;
		int32 ServerSeqAfter = 0;
		int32 OwnerSeqBefore = 0;
		int32 OwnerSeqAfter = 0;
		double StartX = 0.0;
		/** Frames after the move frame at which the server first had the body past half the way; INDEX_NONE when it never got there. */
		int32 ServerArrivalAfterFrames = INDEX_NONE;
		/** The same for the owner's first simulation of each frame. */
		int32 OwnerArrivalAfterFrames = INDEX_NONE;
		/** Server frames the owner first simulated with the body between 5 and 95 percent of the way. */
		int32 OwnerFramesOnTheWay = 0;
		/** The owner's distance from the server at the end, at the same server frames. */
		double OwnerErrorCm = 0.0;
	};

	/** Sets the fixture up with one free-floating body per mode, at rest and clear of the others; false when the fixture could not get there. */
	bool StartFloatingBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<EPhysicsReplicationMode> Modes, TArray<FMovedBody>& OutBodies, const FVector& LinearVelocity = FVector::ZeroVector, float LinearDamping = 0.01f);
	/** Moves every body DistanceCm along X on the server before its next step, in NumMoves equal moves, ticks NumFrames server steps and reads what the owner did. Returns the server frame of the move. */
	int32 MoveBodiesOnServer(TArrayView<FMovedBody> Bodies, UE::NetPhysics::Tests::ENetPhysTeleport Teleport, double DistanceCm, int32 NumMoves, int32 NumFrames);
	/** Checks that a client resimulated exactly once since NumResimsBefore, from the move frame or the one after, and agrees with the server from there on. */
	void CheckOneResimFromMove(const TCHAR* CheckId, int32 ClientIndex, const FMovedBody& Moved, int32 NumResimsBefore, int32 MoveFrame);
	/** Feeds the rows from BaseServerFrame on into the hash, without the client rows of the bodies whose correction depends on the measured ping. */
	void HashRows(TConstArrayView<FMovedBody> Bodies, int32 BaseServerFrame);

	/** TEL-01 with teleport registration as given; its control runs it with np2.ReplicationCache.EnableTeleportRegistration 0. */
	void RunFlaggedTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bTeleportRegistration);
	/** TEL-01b: what the owner renders of a Resimulation body after the resimulation that takes a teleport. */
	void RunTeleportErrorReset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-02 with the heuristic detection as given; its control runs it with np2.PredictiveInterpolation.TeleportDetection.Enabled 0. */
	void RunUnflaggedMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bHeuristicDetection);
	/** TEL-03 with NumWrappingTeleports teleports in the update that is expected to wrap; its control runs it with 7, one short of the wrap. */
	void RunTeleportSequenceWrap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumWrappingTeleports);

	/** TEL-04a: a resimulation on the owner across the frame a PredictiveInterpolation body snapped to its teleport. */
	void RunResimAcrossTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-04b: a resimulation asked for from before the frame a Resimulation body took its teleport. */
	void RunResimRequestAcrossTeleportResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-05a: sleeping bodies teleported along the floor they rest on. */
	void RunSleepingTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-05b: a teleport of a child welded to another body. */
	void RunWeldedChildTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-06: velocity zeroed then teleported, and teleported then given a velocity, in one frame each. */
	void RunTeleportAndVelocityOrders(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-07: a body carried by one teleport a frame, kinematic or simulated. */
	void RunTeleportEveryFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bSimulatePhysics);
	/** TEL-08: a teleport of a body the clients run in Default mode on the physics-thread flow. */
	void RunDefaultOnPhysicsThread(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** TEL-09: one Resimulation body per way of moving it at once: reset physics, teleport physics, a command on the physics thread. */
	void RunTeleportFlavours(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr double TeleportDistanceCm = 500.0;
	static constexpr int32 MinInterpolatedArrivalFrames = 9;
	static constexpr int32 MaxInterpolatedArrivalFrames = 11;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowTeleportSpec)

void FNetPhysFlowTeleportSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("TEL-01 Server teleport with the teleport flag"), [this, Context]()
		{
			RunFlaggedTeleport(Context, /*bTeleportRegistration*/ true);
		}, Needs);

		Control(TEXT("TEL-01"), { TEXT("TEL-01.1") }, [this, Context]()
		{
			RunFlaggedTeleport(Context, /*bTeleportRegistration*/ false);
		}, Needs);

		Case(TEXT("TEL-01b Server teleport with the teleport flag leaves no render error"), [this, Context]()
		{
			RunTeleportErrorReset(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TEL-02 Physics move without the flag"), [this, Context]()
		{
			RunUnflaggedMove(Context, /*bHeuristicDetection*/ true);
		}, Needs);

		Control(TEXT("TEL-02"), { TEXT("TEL-02.2") }, [this, Context]()
		{
			RunUnflaggedMove(Context, /*bHeuristicDetection*/ false);
		}, Needs);

		Case(TEXT("TEL-03 Eight teleports between two updates"), [this, Context]()
		{
			RunTeleportSequenceWrap(Context, /*NumWrappingTeleports*/ 8);
		}, Needs);

		Control(TEXT("TEL-03"), { TEXT("TEL-03.2"), TEXT("TEL-03.3") }, [this, Context]()
		{
			RunTeleportSequenceWrap(Context, /*NumWrappingTeleports*/ 7);
		}, Needs);

		Case(TEXT("TEL-04a Teleport inside the rewind window, then a resim across it"), [this, Context]()
		{
			RunResimAcrossTeleport(Context);
		}, Needs);

		Case(TEXT("TEL-04b Resim asked for across a teleport taken by a resim"), [this, Context]()
		{
			RunResimRequestAcrossTeleportResim(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TEL-05a Teleport of a sleeping body"), [this, Context]()
		{
			RunSleepingTeleport(Context);
		}, Needs);

		Case(TEXT("TEL-05b Teleport of a welded child"), [this, Context]()
		{
			RunWeldedChildTeleport(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TEL-06 Zero velocity then teleport, and teleport then velocity"), [this, Context]()
		{
			RunTeleportAndVelocityOrders(Context);
		}, Needs);

		Case(TEXT("TEL-07a Teleport every frame of a kinematic body"), [this, Context]()
		{
			RunTeleportEveryFrame(Context, TEXT("TEL-07a"), /*bSimulatePhysics*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TEL-07b Teleport every frame of a simulated body"), [this, Context]()
		{
			RunTeleportEveryFrame(Context, TEXT("TEL-07b"), /*bSimulatePhysics*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("TEL-08 Default mode on the physics-thread flow"), [this, Context]()
		{
			RunDefaultOnPhysicsThread(Context);
		}, Needs);

		Case(TEXT("TEL-09 The teleport flavours on a Resimulation body"), [this, Context]()
		{
			RunTeleportFlavours(Context);
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysFlowTeleportSpec::StartFloatingBodies(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, TConstArrayView<EPhysicsReplicationMode> Modes, TArray<FMovedBody>& OutBodies, const FVector& LinearVelocity, float LinearDamping)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	for (int32 ModeIndex = 0; ModeIndex < Modes.Num(); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, 300.0);
		BodyParams.LinearVelocity = LinearVelocity;
		BodyParams.LinearDamping = LinearDamping;
		BodyParams.bEnableGravity = false;
		FMovedBody& Moved = OutBodies.AddDefaulted_GetRef();
		Moved.Body = Host.SpawnBody(BodyParams);
		Moved.ModeName = Modes[ModeIndex] == EPhysicsReplicationMode::Default ? TEXT("Default") : (Modes[ModeIndex] == EPhysicsReplicationMode::PredictiveInterpolation ? TEXT("PredictiveInterpolation") : TEXT("Resimulation"));
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	return Fixture.TickPhysicsFrames(30);
}

int32 FNetPhysFlowTeleportSpec::MoveBodiesOnServer(TArrayView<FMovedBody> Bodies, UE::NetPhysics::Tests::ENetPhysTeleport Teleport, double DistanceCm, int32 NumMoves, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 MoveFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

	for (FMovedBody& Moved : Bodies)
	{
		FNetPhysReceivedMovement ServerMovement;
		FNetPhysReceivedMovement OwnerMovement;
		Host.GetServerMovement(Moved.Body, ServerMovement);
		Host.GetReceivedMovement(Moved.Body, OwnerClient, OwnerMovement);
		Moved.ServerSeqBefore = ServerMovement.TeleportSeq;
		Moved.OwnerSeqBefore = OwnerMovement.TeleportSeq;

		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Moved.Body, ServerRow);
		Moved.StartX = ServerRow.Position.X;
		for (int32 MoveIndex = 1; MoveIndex <= NumMoves; ++MoveIndex)
		{
			Host.TeleportBody(Moved.Body, ServerRow.Position + FVector(DistanceCm * MoveIndex / NumMoves, 0.0, 0.0), ServerRow.Rotation, Teleport);
		}
	}

	Fixture.TickPhysicsFrames(NumFrames);

	const int32 LastFrame = MoveFrame + NumFrames - 1;
	for (FMovedBody& Moved : Bodies)
	{
		FNetPhysReceivedMovement ServerMovement;
		FNetPhysReceivedMovement OwnerMovement;
		Host.GetServerMovement(Moved.Body, ServerMovement);
		Host.GetReceivedMovement(Moved.Body, OwnerClient, OwnerMovement);
		Moved.ServerSeqAfter = ServerMovement.TeleportSeq;
		Moved.OwnerSeqAfter = OwnerMovement.TeleportSeq;

		const int32 ServerArrivalFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, FNetPhysFixture::ServerWorldIndex, Moved.Body, MoveFrame - 2, LastFrame, Moved.StartX + 0.5 * DistanceCm);
		Moved.ServerArrivalAfterFrames = ServerArrivalFrame == INDEX_NONE ? INDEX_NONE : ServerArrivalFrame - MoveFrame;
		const int32 OwnerArrivalFrame = BodyProbes::FindFirstFrameAtOrBeyondX(Fixture, OwnerWorld, Moved.Body, MoveFrame - 2, LastFrame, Moved.StartX + 0.5 * DistanceCm);
		Moved.OwnerArrivalAfterFrames = OwnerArrivalFrame == INDEX_NONE ? INDEX_NONE : OwnerArrivalFrame - MoveFrame;
		Moved.OwnerFramesOnTheWay = BodyProbes::CountFramesWithXBetween(Fixture, OwnerWorld, Moved.Body, MoveFrame - 2, LastFrame, Moved.StartX + 0.05 * DistanceCm, Moved.StartX + 0.95 * DistanceCm);
		Moved.OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Moved.Body, OwnerClient);

		LogValue(*FString::Printf(TEXT("ServerSeqBefore.%s"), Moved.ModeName), Moved.ServerSeqBefore);
		LogValue(*FString::Printf(TEXT("ServerSeqAfter.%s"), Moved.ModeName), Moved.ServerSeqAfter);
		LogValue(*FString::Printf(TEXT("OwnerSeqAfter.%s"), Moved.ModeName), Moved.OwnerSeqAfter);
		LogValue(*FString::Printf(TEXT("ServerArrivalAfterFrames.%s"), Moved.ModeName), Moved.ServerArrivalAfterFrames);
		LogValue(*FString::Printf(TEXT("OwnerArrivalAfterFrames.%s"), Moved.ModeName), Moved.OwnerArrivalAfterFrames);
		LogValue(*FString::Printf(TEXT("OwnerFramesOnTheWay.%s"), Moved.ModeName), Moved.OwnerFramesOnTheWay);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), Moved.ModeName), Moved.OwnerErrorCm);
	}
	return MoveFrame;
}

void FNetPhysFlowTeleportSpec::CheckOneResimFromMove(const TCHAR* CheckId, int32 ClientIndex, const FMovedBody& Moved, int32 NumResimsBefore, int32 MoveFrame)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 ClientWorld = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
	const int32 NumResims = Recorder.NumResims(ClientWorld) - NumResimsBefore;
	int32 StartAfterMove = INDEX_NONE;
	int32 NumFramesCompared = 0;
	double ErrorCm = 0.0;
	if (NumResims >= 1)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(ClientWorld, NumResimsBefore);
		StartAfterMove = Resim.StartServerFrame - MoveFrame;
		const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Moved.Body.Index);
		ErrorCm = Recorder.MeasureMaxPositionError(ClientWorld, FNetPhysFixture::ServerWorldIndex, Moved.Body.Index, Resim.StartServerFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	}
	LogValue(*FString::Printf(TEXT("Resims.Client%d"), ClientIndex), NumResims);
	LogValue(*FString::Printf(TEXT("ResimStartAfterMoveFrames.Client%d"), ClientIndex), StartAfterMove);
	LogValue(*FString::Printf(TEXT("ErrorFromResimStartCm.Client%d"), ClientIndex), ErrorCm);
	Check(CheckId, NumResims == 1 && StartAfterMove >= 0 && StartAfterMove <= 1 && NumFramesCompared > 0 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("client %d resimulated %d times for the %s body (one expected), from %d frames after the move frame (0 or 1 expected), and is at most %.3f cm from the server from there on over %d frames; tolerance %.1f cm"),
			ClientIndex, NumResims, Moved.ModeName, StartAfterMove, ErrorCm, NumFramesCompared, ToleranceCm));
}

void FNetPhysFlowTeleportSpec::HashRows(TConstArrayView<FMovedBody> Bodies, int32 BaseServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	/** Default and PredictiveInterpolation correct a client body by the measured ping, which is wall-clock time, so those client rows differ between runs. */
	TArray<int32> PingDependentBodies;
	for (const FMovedBody& Moved : Bodies)
	{
		FNetPhysBodyStatus Status;
		const bool bResimulation = Fixture.GetHost().GetStatus(Moved.Body, OwnerClient, Status) && Status.RequestedMode == EPhysicsReplicationMode::Resimulation;
		if (!bResimulation)
		{
			PingDependentBodies.Add(Moved.Body.Index);
		}
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowTeleportSpec::RunFlaggedTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bTeleportRegistration)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bTeleportRegistration)
	{
		Options.CVars.Add({ TEXT("np2.ReplicationCache.EnableTeleportRegistration"), TEXT("0") });
	}
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::Default };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(Options, Modes, Bodies))
	{
		return;
	}
	const FMovedBody& Interpolated = Bodies[0];
	const FMovedBody& Resimulated = Bodies[1];
	const FMovedBody& Legacy = Bodies[2];

	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	const int32 NumObserverResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(ObserverClient));
	const int32 MoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, TeleportDistanceCm, /*NumMoves*/ 1, /*NumFrames*/ 90);

	const bool bServerMoved = Interpolated.ServerArrivalAfterFrames == 0 && Resimulated.ServerArrivalAfterFrames == 0 && Legacy.ServerArrivalAfterFrames == 0;
	Check(TEXT("TEL-01.Script"), bServerMoved, FString::Printf(TEXT("the server has every body at the destination from the move frame on (arrival %d, %d and %d frames after it)"),
		Interpolated.ServerArrivalAfterFrames, Resimulated.ServerArrivalAfterFrames, Legacy.ServerArrivalAfterFrames));

	const bool bInterpolatedSeqAdvanced = Interpolated.ServerSeqAfter == ((Interpolated.ServerSeqBefore + 1) & 7) && Interpolated.OwnerSeqAfter == Interpolated.ServerSeqAfter;
	const bool bResimulatedSeqAdvanced = Resimulated.ServerSeqAfter == ((Resimulated.ServerSeqBefore + 1) & 7) && Resimulated.OwnerSeqAfter == Resimulated.ServerSeqAfter;
	Check(TEXT("TEL-01.1"), bInterpolatedSeqAdvanced && bResimulatedSeqAdvanced,
		FString::Printf(TEXT("the teleport sequence advanced by one on the server and reached the owner: PredictiveInterpolation %d -> %d (owner %d), Resimulation %d -> %d (owner %d)"),
			Interpolated.ServerSeqBefore, Interpolated.ServerSeqAfter, Interpolated.OwnerSeqAfter, Resimulated.ServerSeqBefore, Resimulated.ServerSeqAfter, Resimulated.OwnerSeqAfter));

	Check(TEXT("TEL-01.2"), Interpolated.OwnerArrivalAfterFrames != INDEX_NONE && Interpolated.OwnerFramesOnTheWay == 0 && Interpolated.OwnerErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the PredictiveInterpolation body on the owner went to the destination in one step: arrived %d frames after the move frame, %d frames between 5 and 95 percent of the way (none expected), %.3f cm from the server at the end; tolerance %.1f cm"),
			Interpolated.OwnerArrivalAfterFrames, Interpolated.OwnerFramesOnTheWay, Interpolated.OwnerErrorCm, ToleranceCm));

	/** PredictiveInterpolation is not predicted: the owner snaps on the frame it simulates when the state arrives. The window is the first clean run's 10 frames, give or take one. */
	Check(TEXT("TEL-01.3"), Interpolated.OwnerArrivalAfterFrames >= MinInterpolatedArrivalFrames && Interpolated.OwnerArrivalAfterFrames <= MaxInterpolatedArrivalFrames,
		FString::Printf(TEXT("the PredictiveInterpolation body on the owner snapped %d frames after the move frame, expected %d to %d: the owner's lead plus the lag"), Interpolated.OwnerArrivalAfterFrames, MinInterpolatedArrivalFrames, MaxInterpolatedArrivalFrames));

	CheckOneResimFromMove(TEXT("TEL-01.4"), OwnerClient, Resimulated, NumOwnerResimsBefore, MoveFrame);
	CheckOneResimFromMove(TEXT("TEL-01.5"), ObserverClient, Resimulated, NumObserverResimsBefore, MoveFrame);

	/** Characterization: a Default-mode server actor never reads the state cache, so its teleport sequence does not advance. */
	Check(TEXT("TEL-01.6"), Legacy.ServerSeqAfter == Legacy.ServerSeqBefore && Legacy.OwnerSeqAfter == Legacy.ServerSeqBefore,
		FString::Printf(TEXT("the Default body's teleport sequence did not advance: server %d -> %d, owner %d"), Legacy.ServerSeqBefore, Legacy.ServerSeqAfter, Legacy.OwnerSeqAfter));

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunUnflaggedMove(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bHeuristicDetection)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (!bHeuristicDetection)
	{
		Options.CVars.Add({ TEXT("np2.PredictiveInterpolation.TeleportDetection.Enabled"), TEXT("0") });
	}
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(Options, Modes, Bodies))
	{
		return;
	}
	const FMovedBody& Interpolated = Bodies[0];
	const FMovedBody& Resimulated = Bodies[1];

	const int32 NumOwnerResimsBefore = Fixture.GetRecorder().NumResims(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	const int32 MoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::Unflagged, TeleportDistanceCm, /*NumMoves*/ 1, /*NumFrames*/ 90);

	Check(TEXT("TEL-02.Script"), Interpolated.ServerArrivalAfterFrames == 0 && Resimulated.ServerArrivalAfterFrames == 0,
		FString::Printf(TEXT("the server has both bodies at the destination from the move frame on (arrival %d and %d frames after it)"), Interpolated.ServerArrivalAfterFrames, Resimulated.ServerArrivalAfterFrames));

	Check(TEXT("TEL-02.1"), Interpolated.ServerSeqAfter == Interpolated.ServerSeqBefore && Resimulated.ServerSeqAfter == Resimulated.ServerSeqBefore,
		FString::Printf(TEXT("a move without the flag does not advance the teleport sequence: PredictiveInterpolation %d -> %d, Resimulation %d -> %d"),
			Interpolated.ServerSeqBefore, Interpolated.ServerSeqAfter, Resimulated.ServerSeqBefore, Resimulated.ServerSeqAfter));

	Check(TEXT("TEL-02.2"), Interpolated.OwnerArrivalAfterFrames != INDEX_NONE && Interpolated.OwnerFramesOnTheWay == 0 && Interpolated.OwnerErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the PredictiveInterpolation body on the owner went to the destination in one step: arrived %d frames after the move frame, %d frames between 5 and 95 percent of the way (none expected), %.3f cm from the server at the end; tolerance %.1f cm"),
			Interpolated.OwnerArrivalAfterFrames, Interpolated.OwnerFramesOnTheWay, Interpolated.OwnerErrorCm, ToleranceCm));

	CheckOneResimFromMove(TEXT("TEL-02.3"), OwnerClient, Resimulated, NumOwnerResimsBefore, MoveFrame);

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunTeleportSequenceWrap(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 NumWrappingTeleports)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	FMovedBody& Interpolated = Bodies[0];

	/** Both moves stay below the 200 cm at which PredictiveInterpolation takes a jump for a teleport by itself, so only the sequence can announce them. */
	constexpr double ShortDistanceCm = 150.0;
	const int32 FirstMoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, ShortDistanceCm, /*NumMoves*/ 3, /*NumFrames*/ 90);
	Check(TEXT("TEL-03.1"), Interpolated.OwnerSeqAfter == ((Interpolated.OwnerSeqBefore + 3) & 7) && Interpolated.OwnerArrivalAfterFrames != INDEX_NONE && Interpolated.OwnerFramesOnTheWay == 0 && Interpolated.OwnerErrorCm <= ToleranceCm,
		FString::Printf(TEXT("three teleports in one update: the owner's sequence went %d -> %d (three more expected) and the body went to the destination in one step (%d frames on the way, %.3f cm from the server at the end)"),
			Interpolated.OwnerSeqBefore, Interpolated.OwnerSeqAfter, Interpolated.OwnerFramesOnTheWay, Interpolated.OwnerErrorCm));

	MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, ShortDistanceCm, NumWrappingTeleports, /*NumFrames*/ 150);

	/** Characterization: the sequence is 3 bits, so eight teleports between two updates read as none. */
	Check(TEXT("TEL-03.2"), Interpolated.ServerSeqAfter == Interpolated.ServerSeqBefore && Interpolated.OwnerSeqAfter == Interpolated.OwnerSeqBefore,
		FString::Printf(TEXT("%d teleports in one update leave the sequence where it was: server %d -> %d, owner %d -> %d"), NumWrappingTeleports, Interpolated.ServerSeqBefore, Interpolated.ServerSeqAfter, Interpolated.OwnerSeqBefore, Interpolated.OwnerSeqAfter));

	/** Characterization: with the teleports hidden the owner interpolates to the destination instead of snapping. */
	Check(TEXT("TEL-03.3"), Interpolated.OwnerFramesOnTheWay > 0 && Interpolated.OwnerErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the owner took %d frames between 5 and 95 percent of the way (more than none expected) and is %.3f cm from the server at the end; tolerance %.1f cm"), Interpolated.OwnerFramesOnTheWay, Interpolated.OwnerErrorCm, ToleranceCm));

	HashRows(Bodies, FirstMoveFrame);
}

void FNetPhysFlowTeleportSpec::RunResimAcrossTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** A PredictiveInterpolation body takes a teleport by a snap, with no resimulation; a Resimulation body beside it gives the owner something to resimulate for. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	const FNetPhysBodyId Requester = Bodies[1].Body;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** Fourteen server frames on, the owner has snapped the body to the destination, and the frame it snapped on is still inside its rewind window. */
	const int32 NumResimsBeforeMove = Recorder.NumResims(OwnerWorld);
	TArrayView<FMovedBody> Teleported = MakeArrayView(Bodies.GetData(), 1);
	const int32 MoveFrame = MoveBodiesOnServer(Teleported, ENetPhysTeleport::TeleportPhysics, TeleportDistanceCm, /*NumMoves*/ 1, /*NumFrames*/ 14);
	const FMovedBody& Moved = Bodies[0];
	const int32 NumResimsForMove = Recorder.NumResims(OwnerWorld) - NumResimsBeforeMove;
	const int32 SnapFrame = Moved.OwnerArrivalAfterFrames == INDEX_NONE ? INDEX_NONE : MoveFrame + Moved.OwnerArrivalAfterFrames;
	const int32 Depth = Fixture.GetUpcomingServerFrame(OwnerWorld) - SnapFrame + 5;
	if (!Check(TEXT("TEL-04a.Script"), SnapFrame != INDEX_NONE && NumResimsForMove == 0 && Depth <= 28,
		FString::Printf(TEXT("the owner snapped the body %d frames after the move frame without a resimulation (%d ran) and the snap is %d frames back, inside the rewind window"), Moved.OwnerArrivalAfterFrames, NumResimsForMove, Depth - 5)))
	{
		return;
	}

	const int32 NumResimsBeforeRequest = Recorder.NumResims(OwnerWorld);
	Fixture.RequestResim(Requester, OwnerClient, Depth);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsAfterRequest = Recorder.NumResims(OwnerWorld) - NumResimsBeforeRequest;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBeforeRequest);
	const int32 ResimHeadFrame = Resim.StartServerFrame + Resim.NumSteps;
	if (!Check(TEXT("TEL-04a.Script"), NumResimsAfterRequest >= 1 && Resim.StartServerFrame < SnapFrame && ResimHeadFrame > SnapFrame,
		FString::Printf(TEXT("the owner resimulated %d times after the request, first over server frames %d to %d, across the frame %d it snapped on"), NumResimsAfterRequest, Resim.StartServerFrame, ResimHeadFrame, SnapFrame)))
	{
		return;
	}

	/** From the first step simulated forward again after the resimulation the body has to be where the server has it: not back where it came from, not a second teleport further. */
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Moved.Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorAfterResimCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Moved.Body.Index, ResimHeadFrame, LatestServerFrame, ENetPhysPass::First, NumFramesCompared);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Moved.Body, OwnerClient);
	LogValue(TEXT("ResimsAfterRequest"), NumResimsAfterRequest);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("OwnerErrorAfterResimCm"), ErrorAfterResimCm);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	Check(TEXT("TEL-04a.1"), ErrorAtEndCm <= ToleranceCm, FString::Printf(TEXT("after a resimulation across the teleport the body on the owner ends %.3f cm from the server's; tolerance %.1f cm"), ErrorAtEndCm, ToleranceCm));
	Check(TEXT("TEL-04a.2"), NumFramesCompared > 0 && ErrorAfterResimCm <= ToleranceCm,
		FString::Printf(TEXT("the teleport was neither undone nor done twice: on the %d frames from the end of the resimulation on the owner is at most %.3f cm from the server; tolerance %.1f cm"), NumFramesCompared, ErrorAfterResimCm, ToleranceCm));

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunSleepingTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* ModeNames[] = { TEXT("PredictiveInterpolation"), TEXT("Resimulation") };
	TArray<FMovedBody> Bodies;
	for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(Modes); ++ModeIndex)
	{
		FNetPhysBodyParams BodyParams;
		BodyParams.Mode = Modes[ModeIndex];
		BodyParams.Location = FVector(0.0, 400.0 * ModeIndex, Host.GetBodyHalfHeight() + 1.0);
		BodyParams.bAllowSleep = true;
		FMovedBody& Moved = Bodies.AddDefaulted_GetRef();
		Moved.Body = Host.SpawnBody(BodyParams);
		Moved.ModeName = ModeNames[ModeIndex];
	}
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const FNetPhysBodyId FirstBody = Bodies[0].Body;
	const FNetPhysBodyId SecondBody = Bodies[1].Body;
	const bool bAsleep = Fixture.TickUntil([this, FirstBody, SecondBody]()
	{
		FNetPhysStateRow FirstRow;
		FNetPhysStateRow SecondRow;
		return BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, FirstBody, FirstRow) && FirstRow.bSleeping
			&& BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, SecondBody, SecondRow) && SecondRow.bSleeping;
	}, 300);
	if (!Check(TEXT("TEL-05a.Script"), bAsleep, TEXT("both bodies fell asleep on the server within 300 engine frames")))
	{
		return;
	}
	Fixture.TickPhysicsFrames(60);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	constexpr double DistanceCm = 300.0;
	constexpr int32 NumFrames = 150;
	const int32 MoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, DistanceCm, /*NumMoves*/ 1, NumFrames);

	for (const FMovedBody& Moved : Bodies)
	{
		int32 NumServerFramesAwake = 0;
		int32 NumFramesCompared = 0;
		int32 NumSleepMismatches = 0;
		for (int32 ServerFrame = MoveFrame; ServerFrame < MoveFrame + NumFrames; ++ServerFrame)
		{
			FNetPhysStateRow ServerRow;
			FNetPhysStateRow OwnerRow;
			if (!Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Moved.Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
			{
				continue;
			}
			NumServerFramesAwake += ServerRow.bSleeping ? 0 : 1;
			/** The last second is judged: by then every client has had the time to do what the server did. */
			if (ServerFrame >= MoveFrame + NumFrames - 30 && Recorder.FindState(OwnerWorld, Moved.Body.Index, ServerFrame, ENetPhysPass::Last, OwnerRow))
			{
				++NumFramesCompared;
				NumSleepMismatches += (ServerRow.bSleeping != OwnerRow.bSleeping) ? 1 : 0;
			}
		}
		LogValue(*FString::Printf(TEXT("ServerFramesAwake.%s"), Moved.ModeName), NumServerFramesAwake);
		LogValue(*FString::Printf(TEXT("SleepMismatchFrames.%s"), Moved.ModeName), NumSleepMismatches);
		Check(TEXT("TEL-05a.Script"), Moved.ServerArrivalAfterFrames == 0, FString::Printf(TEXT("the server has the %s body at the destination from the move frame on (arrival %d frames after it)"), Moved.ModeName, Moved.ServerArrivalAfterFrames));
		Check(*FString::Printf(TEXT("TEL-05a.1.%s"), Moved.ModeName), Moved.OwnerErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the sleeping %s body teleported %.0f cm ends %.3f cm from the server's on the owner; tolerance %.1f cm"), Moved.ModeName, DistanceCm, Moved.OwnerErrorCm, ToleranceCm));
		Check(*FString::Printf(TEXT("TEL-05a.2.%s"), Moved.ModeName), NumFramesCompared > 0 && NumSleepMismatches == 0,
			FString::Printf(TEXT("in the last second the owner has the %s body asleep or awake as the server has on %d of %d frames (the server had it awake on %d frames after the teleport)"), Moved.ModeName, NumFramesCompared - NumSleepMismatches, NumFramesCompared, NumServerFramesAwake));
	}

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunTeleportAndVelocityOrders(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** Damped, so a body given a velocity comes to rest and an interpolated body is judged where it ends. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies, FVector::ZeroVector, /*LinearDamping*/ 2.0f))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const FVector Velocity(0.0, 300.0, 0.0);

	for (const FMovedBody& Moved : Bodies)
	{
		Host.SetBodyLinearVelocity(Moved.Body, FNetPhysFixture::ServerWorldIndex, Velocity);
	}
	Fixture.TickPhysicsFrames(5);
	for (const FMovedBody& Moved : Bodies)
	{
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		BodyProbes::GetBodyPose(Fixture, Moved.Body, FNetPhysFixture::ServerWorldIndex, Location, Rotation);
		Host.SetBodyLinearVelocity(Moved.Body, FNetPhysFixture::ServerWorldIndex, FVector::ZeroVector);
		Host.TeleportBody(Moved.Body, Location + FVector(TeleportDistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
	}
	Fixture.TickPhysicsFrames(90);
	for (const FMovedBody& Moved : Bodies)
	{
		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Moved.Body, ServerRow);
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Moved.Body, OwnerClient);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.ZeroThenTeleport.%s"), Moved.ModeName), ErrorCm);
		Check(TEXT("TEL-06.Script"), ServerRow.Position.X >= 0.9 * TeleportDistanceCm && ServerRow.LinearVelocity.Size() <= 1.0,
			FString::Printf(TEXT("the server has the %s body at the destination (x %.1f) and at rest (%.3f cm/s)"), Moved.ModeName, ServerRow.Position.X, ServerRow.LinearVelocity.Size()));
		Check(*FString::Printf(TEXT("TEL-06.1.%s"), Moved.ModeName), ErrorCm <= ToleranceCm,
			FString::Printf(TEXT("velocity zeroed, then teleported: the %s body ends %.3f cm from the server's on the owner; tolerance %.1f cm"), Moved.ModeName, ErrorCm, ToleranceCm));
	}

	for (const FMovedBody& Moved : Bodies)
	{
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		BodyProbes::GetBodyPose(Fixture, Moved.Body, FNetPhysFixture::ServerWorldIndex, Location, Rotation);
		Host.TeleportBody(Moved.Body, Location + FVector(TeleportDistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
		Host.SetBodyLinearVelocity(Moved.Body, FNetPhysFixture::ServerWorldIndex, -Velocity);
	}
	Fixture.TickPhysicsFrames(180);
	for (const FMovedBody& Moved : Bodies)
	{
		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Moved.Body, ServerRow);
		const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Moved.Body, OwnerClient);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.TeleportThenVelocity.%s"), Moved.ModeName), ErrorCm);
		Check(TEXT("TEL-06.Script"), ServerRow.Position.X >= 1.9 * TeleportDistanceCm,
			FString::Printf(TEXT("the server has the %s body at the second destination (x %.1f)"), Moved.ModeName, ServerRow.Position.X));
		Check(*FString::Printf(TEXT("TEL-06.2.%s"), Moved.ModeName), ErrorCm <= ToleranceCm,
			FString::Printf(TEXT("teleported, then given a velocity: the %s body ends %.3f cm from the server's on the owner; tolerance %.1f cm"), Moved.ModeName, ErrorCm, ToleranceCm));
	}

	HashRows(Bodies, BaseServerFrame);
}

void FNetPhysFlowTeleportSpec::RunTeleportEveryFrame(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CaseId, bool bSimulatePhysics)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(0.0, 0.0, 300.0);
	BodyParams.bEnableGravity = false;
	BodyParams.bSimulatePhysics = bSimulatePhysics;
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated() || !Fixture.TickPhysicsFrames(30))
	{
		return;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	FVector StartLocation = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Body, FNetPhysFixture::ServerWorldIndex, StartLocation, Rotation);

	/** Three seconds of a body carried 150 cm/s by teleports alone. */
	constexpr int32 NumTeleportFrames = 90;
	constexpr double StepCm = 5.0;
	for (int32 Frame = 0; Frame < NumTeleportFrames; ++Frame)
	{
		Host.TeleportBody(Body, StartLocation + FVector(StepCm * (Frame + 1), 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
		Fixture.TickFrames(1);
	}
	const int32 NumResimsWhileMoving = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	int32 NumEarlyFrames = 0;
	int32 NumLateFrames = 0;
	const double EarlyErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, StartFrame + 30, StartFrame + 59, ENetPhysPass::First, NumEarlyFrames);
	const double LateErrorCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, StartFrame + 60, StartFrame + 89, ENetPhysPass::First, NumLateFrames);

	Fixture.TickPhysicsFrames(60);
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	const int32 NumResimsInAll = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	FNetPhysStateRow ServerRow;
	BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow);
	LogValue(TEXT("ResimsWhileMoving"), NumResimsWhileMoving);
	LogValue(TEXT("ResimsInAll"), NumResimsInAll);
	LogValue(TEXT("OwnerErrorSecondSecondCm"), EarlyErrorCm);
	LogValue(TEXT("OwnerErrorThirdSecondCm"), LateErrorCm);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	Check(*FString::Printf(TEXT("%s.Script"), CaseId), FMath::Abs(ServerRow.Position.X - StartLocation.X - StepCm * NumTeleportFrames) <= 1.0 && NumEarlyFrames > 0 && NumLateFrames > 0,
		FString::Printf(TEXT("the server carried the body %.1f cm by teleports, %.0f cm expected"), ServerRow.Position.X - StartLocation.X, StepCm * NumTeleportFrames));

	/** The owner trails a body it cannot predict; the trail must not grow from the second second of the motion to the third, and must be gone at rest. */
	Check(*FString::Printf(TEXT("%s.1"), CaseId), LateErrorCm <= EarlyErrorCm + ToleranceCm && ErrorAtEndCm <= ToleranceCm,
		FString::Printf(TEXT("the owner is at most %.3f cm from the server in the second second of the motion and %.3f cm in the third (no more expected), and %.3f cm at rest; tolerance %.1f cm"), EarlyErrorCm, LateErrorCm, ErrorAtEndCm, ToleranceCm));
	Check(*FString::Printf(TEXT("%s.2"), CaseId), NumResimsWhileMoving * 4 <= NumTeleportFrames,
		FString::Printf(TEXT("the owner resimulated %d times in the %d frames of the motion; no more than one frame in four expected"), NumResimsWhileMoving, NumTeleportFrames));

	Recorder.AddRowsToHash(RecorderHash, StartFrame);
}

void FNetPhysFlowTeleportSpec::RunDefaultOnPhysicsThread(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.EnableDefaultReplication"), TEXT("1") });
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::PredictiveInterpolation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(Options, Modes, Bodies))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FMovedBody& Moved = Bodies[0];
	Moved.ModeName = TEXT("Default");

	/** The server keeps a mode that stamps its states; the clients run the body in Default, which then takes the physics-thread flow. */
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		Host.SetBodyMode(Moved.Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex), EPhysicsReplicationMode::Default);
	}
	Fixture.TickPhysicsFrames(30);
	Fixture.ResetStatusSummaries();

	/** Below the 400 cm at which Default replication snaps by distance alone. */
	constexpr double ShortDistanceCm = 150.0;
	const int32 MoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, ShortDistanceCm, /*NumMoves*/ 1, /*NumFrames*/ 150);
	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Moved.Body, OwnerClient);
	Check(TEXT("TEL-08.Script"), Summary.NumPolls > 0 && Summary.NumPollsWithTarget == Summary.NumPolls && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Default),
		FString::Printf(TEXT("the body ran Default replication on the physics thread of the owner throughout (%d of %d frames with a status, modes seen 0x%x)"), Summary.NumPollsWithTarget, Summary.NumPolls, Summary.EffectiveModesSeen));

	/** Characterization: the teleport is announced to the owner, and Default replication on the physics thread does not act on it. */
	Check(TEXT("TEL-08.1"), Moved.OwnerSeqAfter == ((Moved.OwnerSeqBefore + 1) & 7) && Moved.OwnerFramesOnTheWay > 0,
		FString::Printf(TEXT("the owner's teleport sequence went %d -> %d (one more expected) and the body took %d frames between 5 and 95 percent of the way (more than none: no snap)"), Moved.OwnerSeqBefore, Moved.OwnerSeqAfter, Moved.OwnerFramesOnTheWay));
	Check(TEXT("TEL-08.2"), Moved.OwnerErrorCm <= ToleranceCm, FString::Printf(TEXT("the body ends %.3f cm from the server's on the owner; tolerance %.1f cm"), Moved.OwnerErrorCm, ToleranceCm));

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunTeleportFlavours(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** Drifting, so a flavour that resets the velocity shows. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::Resimulation };
	const TCHAR* FlavourNames[] = { TEXT("ResetPhysics"), TEXT("TeleportPhysics"), TEXT("SolverCommand") };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies, FVector(100.0, 0.0, 0.0)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 MoveFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

	int32 SeqBefore[UE_ARRAY_COUNT(FlavourNames)];
	FVector Destination[UE_ARRAY_COUNT(FlavourNames)];
	for (int32 FlavourIndex = 0; FlavourIndex < UE_ARRAY_COUNT(FlavourNames); ++FlavourIndex)
	{
		const FNetPhysBodyId Body = Bodies[FlavourIndex].Body;
		FNetPhysReceivedMovement ServerMovement;
		Host.GetServerMovement(Body, ServerMovement);
		SeqBefore[FlavourIndex] = ServerMovement.TeleportSeq;
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		BodyProbes::GetBodyPose(Fixture, Body, FNetPhysFixture::ServerWorldIndex, Location, Rotation);
		Destination[FlavourIndex] = Location + FVector(0.0, 0.0, TeleportDistanceCm);
		if (FlavourIndex == 0)
		{
			Host.TeleportBody(Body, Destination[FlavourIndex], Rotation, ENetPhysTeleport::ResetPhysics);
		}
		else if (FlavourIndex == 1)
		{
			Host.TeleportBody(Body, Destination[FlavourIndex], Rotation, ENetPhysTeleport::TeleportPhysics);
		}
		else
		{
			/** A move and a stop made by one command on the physics thread, which no game thread call announces. */
			FNetPhysStateRow ServerRow;
			BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow);
			FNetPhysPerturbation Move;
			Move.Position = Destination[FlavourIndex] - Location;
			Move.LinearVelocity = -ServerRow.LinearVelocity;
			Fixture.GetRecorder().PerturbBody(FNetPhysFixture::ServerWorldIndex, Body.Index, Move);
		}
	}
	Fixture.TickPhysicsFrames(90);
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld) - NumResimsBefore);

	int32 SeqAdvance[UE_ARRAY_COUNT(FlavourNames)];
	double ServerSpeed[UE_ARRAY_COUNT(FlavourNames)];
	for (int32 FlavourIndex = 0; FlavourIndex < UE_ARRAY_COUNT(FlavourNames); ++FlavourIndex)
	{
		const FNetPhysBodyId Body = Bodies[FlavourIndex].Body;
		FNetPhysReceivedMovement ServerMovement;
		Host.GetServerMovement(Body, ServerMovement);
		SeqAdvance[FlavourIndex] = (ServerMovement.TeleportSeq - SeqBefore[FlavourIndex]) & 7;
		FNetPhysStateRow ServerRow;
		BodyProbes::FindLatestState(Fixture, FNetPhysFixture::ServerWorldIndex, Body, ServerRow);
		ServerSpeed[FlavourIndex] = ServerRow.LinearVelocity.Size();
		const double OwnerErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
		const double ObserverErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, ObserverClient);
		LogValue(*FString::Printf(TEXT("SeqAdvance.%s"), FlavourNames[FlavourIndex]), SeqAdvance[FlavourIndex]);
		LogValue(*FString::Printf(TEXT("ServerSpeedAfter.%s"), FlavourNames[FlavourIndex]), ServerSpeed[FlavourIndex]);
		LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), FlavourNames[FlavourIndex]), OwnerErrorCm);
		LogValue(*FString::Printf(TEXT("ObserverErrorCm.%s"), FlavourNames[FlavourIndex]), ObserverErrorCm);
		Check(TEXT("TEL-09.Script"), FMath::Abs(ServerRow.Position.Z - Destination[FlavourIndex].Z) <= 1.0,
			FString::Printf(TEXT("the server has the %s body at the height it was moved to (z %.1f, %.1f expected)"), FlavourNames[FlavourIndex], ServerRow.Position.Z, Destination[FlavourIndex].Z));
		Check(*FString::Printf(TEXT("TEL-09.1.%s"), FlavourNames[FlavourIndex]), OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the body moved by %s ends %.3f cm from the server's on the owner and %.3f cm on the observer; tolerance %.1f cm"), FlavourNames[FlavourIndex], OwnerErrorCm, ObserverErrorCm, ToleranceCm));
	}

	/** Characterization: both game-thread flavours register a teleport, a move by a command on the physics thread registers none. */
	Check(TEXT("TEL-09.2"), SeqAdvance[0] == 1 && SeqAdvance[1] == 1 && SeqAdvance[2] == 0,
		FString::Printf(TEXT("the teleport sequence advanced by %d for ResetPhysics (1 expected), %d for TeleportPhysics (1 expected) and %d for the solver command (0 expected)"), SeqAdvance[0], SeqAdvance[1], SeqAdvance[2]));

	/** Characterization: neither game-thread flavour changes the velocity of a single simulated body; the solver command of the case zeroes it itself. */
	Check(TEXT("TEL-09.3"), ServerSpeed[0] >= 50.0 && ServerSpeed[1] >= 50.0 && ServerSpeed[2] <= 1.0,
		FString::Printf(TEXT("3 s after the move the server has the body at %.2f cm/s for ResetPhysics and %.2f cm/s for TeleportPhysics (the 100 cm/s it had, less damping, expected) and %.2f cm/s for the solver command (0 expected)"), ServerSpeed[0], ServerSpeed[1], ServerSpeed[2]));

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunResimRequestAcrossTeleportResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** Drifting across the direction of the teleport, so a teleport undone or done twice shows on whatever frame it is read. */
	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies, FVector(0.0, 100.0, 0.0)))
	{
		return;
	}
	const FMovedBody& Moved = Bodies[0];
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	const int32 NumResimsBeforeMove = Recorder.NumResims(OwnerWorld);
	const int32 MoveFrame = MoveBodiesOnServer(Bodies, ENetPhysTeleport::TeleportPhysics, TeleportDistanceCm, /*NumMoves*/ 1, /*NumFrames*/ 12);
	const int32 NumResimsForMove = Recorder.NumResims(OwnerWorld) - NumResimsBeforeMove;
	const int32 Depth = Fixture.GetUpcomingServerFrame(OwnerWorld) - MoveFrame + 5;
	if (!Check(TEXT("TEL-04b.Script"), NumResimsForMove == 1 && Depth <= 28, FString::Printf(TEXT("the owner resimulated %d times for the teleport (once expected) and the teleport frame is %d frames back, inside the rewind window"), NumResimsForMove, Depth - 5)))
	{
		return;
	}

	const int32 NumResimsBeforeRequest = Recorder.NumResims(OwnerWorld);
	Fixture.RequestResim(Moved.Body, OwnerClient, Depth);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsAfterRequest = Recorder.NumResims(OwnerWorld) - NumResimsBeforeRequest;
	const double ErrorAtEndCm = BodyProbes::MeasureClientErrorNow(Fixture, Moved.Body, OwnerClient);
	int32 NumFramesCompared = 0;
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Moved.Body.Index);
	const double ErrorSinceMoveCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Moved.Body.Index, MoveFrame + 1, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	LogValue(TEXT("ResimsAfterRequest"), NumResimsAfterRequest);
	LogValue(TEXT("OwnerErrorAtEndCm"), ErrorAtEndCm);
	LogValue(TEXT("OwnerErrorSinceTeleportCm"), ErrorSinceMoveCm);

	/** Characterization: a Resimulation body takes a teleport by a resimulation, and no later resimulation may start at or before the frame that one started on, so none can cross the teleport. */
	Check(TEXT("TEL-04b.1"), NumResimsAfterRequest == 0, FString::Printf(TEXT("a resimulation asked for from 5 frames before the teleport frame ran %d times, none expected: the frame is blocked"), NumResimsAfterRequest));
	Check(TEXT("TEL-04b.2"), NumFramesCompared > 0 && ErrorSinceMoveCm <= ToleranceCm && ErrorAtEndCm <= ToleranceCm,
		FString::Printf(TEXT("the body stays at the destination: the owner is at most %.3f cm from the server on the %d frames after the teleport frame and %.3f cm at the end; tolerance %.1f cm"), ErrorSinceMoveCm, NumFramesCompared, ErrorAtEndCm, ToleranceCm));

	HashRows(Bodies, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunWeldedChildTeleport(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Parent = Bodies[0].Body;
	const FNetPhysBodyId Child = Bodies[1].Body;
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.AttachBody(Child, Parent, /*bWeld*/ true);
	Fixture.TickPhysicsFrames(60);

	const int32 MoveFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	FNetPhysReceivedMovement ParentBefore;
	FNetPhysReceivedMovement ChildBefore;
	Host.GetServerMovement(Parent, ParentBefore);
	Host.GetServerMovement(Child, ChildBefore);
	FVector ChildStart = FVector::ZeroVector;
	FVector ParentStart = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Parent, FNetPhysFixture::ServerWorldIndex, ParentStart, Rotation);
	BodyProbes::GetBodyPose(Fixture, Child, FNetPhysFixture::ServerWorldIndex, ChildStart, Rotation);
	constexpr double DistanceCm = 300.0;
	Host.TeleportBody(Child, ChildStart + FVector(DistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
	Fixture.TickPhysicsFrames(90);

	FNetPhysReceivedMovement ParentAfter;
	FNetPhysReceivedMovement ChildAfter;
	Host.GetServerMovement(Parent, ParentAfter);
	Host.GetServerMovement(Child, ChildAfter);
	FVector ChildEnd = FVector::ZeroVector;
	FVector ParentEnd = FVector::ZeroVector;
	FVector OwnerChildEnd = FVector::ZeroVector;
	BodyProbes::GetBodyPose(Fixture, Parent, FNetPhysFixture::ServerWorldIndex, ParentEnd, Rotation);
	BodyProbes::GetBodyPose(Fixture, Child, FNetPhysFixture::ServerWorldIndex, ChildEnd, Rotation);
	const bool bOwnerHasChild = BodyProbes::GetBodyPose(Fixture, Child, OwnerWorld, OwnerChildEnd, Rotation);
	const double ChildMovedCm = ChildEnd.X - ChildStart.X;
	const double ParentMovedCm = FVector::Dist(ParentEnd, ParentStart);
	const double OwnerChildOffsetCm = bOwnerHasChild ? FVector::Dist(OwnerChildEnd, ChildEnd) : -1.0;
	LogValue(TEXT("ServerChildMovedCm"), ChildMovedCm);
	LogValue(TEXT("ServerParentMovedCm"), ParentMovedCm);
	LogValue(TEXT("ParentSeqBefore"), ParentBefore.TeleportSeq);
	LogValue(TEXT("ParentSeqAfter"), ParentAfter.TeleportSeq);
	LogValue(TEXT("ChildSeqBefore"), ChildBefore.TeleportSeq);
	LogValue(TEXT("ChildSeqAfter"), ChildAfter.TeleportSeq);
	LogValue(TEXT("ChildRepPhysics"), ChildAfter.bRepPhysics ? 1 : 0);
	LogValue(TEXT("OwnerChildOffsetCm"), OwnerChildOffsetCm);
	Check(TEXT("TEL-05b.Script"), FMath::Abs(ChildMovedCm - DistanceCm) <= 1.0 && !ChildBefore.bRepPhysics,
		FString::Printf(TEXT("the welded child (replicated as physics: %d, 0 expected) moved %.1f cm on the server, %.0f cm expected"), ChildBefore.bRepPhysics ? 1 : 0, ChildMovedCm, DistanceCm));

	/** Characterization: a teleport of a welded child registers no teleport, on the child or on the body it is welded to. */
	Check(TEXT("TEL-05b.1"), ParentAfter.TeleportSeq == ParentBefore.TeleportSeq && ChildAfter.TeleportSeq == ChildBefore.TeleportSeq,
		FString::Printf(TEXT("the teleport sequence of the parent went %d -> %d and of the welded child %d -> %d on the server; no advance expected"), ParentBefore.TeleportSeq, ParentAfter.TeleportSeq, ChildBefore.TeleportSeq, ChildAfter.TeleportSeq));

	RecorderHash.Add(static_cast<int32>(ParentAfter.TeleportSeq));
	RecorderHash.Add(static_cast<int32>(ChildAfter.TeleportSeq));
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, MoveFrame);
}

void FNetPhysFlowTeleportSpec::RunTeleportErrorReset(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Resimulation };
	TArray<FMovedBody> Bodies;
	if (!StartFloatingBodies(MakeFixtureOptions(Context), Modes, Bodies))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Bodies[0].Body;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	constexpr int32 NumWatchedFrames = 40;

	/** First a resimulation for a body the owner alone moved: it leaves a render error to decay, which shows the reading below sees one. */
	const int32 NumResimsBeforeDisplace = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(50.0, 0.0, 0.0));
	double MaxErrorAfterDisplaceCm = 0.0;
	for (int32 Frame = 0; Frame < NumWatchedFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		FNetPhysRenderedPose Pose;
		Host.GetRenderedPose(Body, OwnerWorld, Pose);
		MaxErrorAfterDisplaceCm = FMath::Max(MaxErrorAfterDisplaceCm, Pose.ErrorOffsetAtTickEnd.Size());
	}
	const int32 NumResimsForDisplace = Recorder.NumResims(OwnerWorld) - NumResimsBeforeDisplace;
	Fixture.TickPhysicsFrames(60);
	LogValue(TEXT("ResimsForDisplace"), NumResimsForDisplace);
	LogValue(TEXT("MaxRenderErrorAfterDisplaceCm"), MaxErrorAfterDisplaceCm);
	if (!Check(TEXT("TEL-01b.Script"), NumResimsForDisplace == 1 && MaxErrorAfterDisplaceCm >= 5.0,
		FString::Printf(TEXT("a resimulation for a body the owner moved 50 cm (%d ran, one expected) leaves a render error of up to %.3f cm to decay, at least 5 cm expected"), NumResimsForDisplace, MaxErrorAfterDisplaceCm)))
	{
		return;
	}

	FVector Location = FVector::ZeroVector;
	FQuat Rotation = FQuat::Identity;
	BodyProbes::GetBodyPose(Fixture, Body, FNetPhysFixture::ServerWorldIndex, Location, Rotation);
	const int32 NumResimsBeforeTeleport = Recorder.NumResims(OwnerWorld);
	Host.TeleportBody(Body, Location + FVector(TeleportDistanceCm, 0.0, 0.0), Rotation, ENetPhysTeleport::TeleportPhysics);
	double MaxErrorAfterTeleportCm = 0.0;
	for (int32 Frame = 0; Frame < NumWatchedFrames; ++Frame)
	{
		Fixture.TickFrames(1);
		FNetPhysRenderedPose Pose;
		Host.GetRenderedPose(Body, OwnerWorld, Pose);
		MaxErrorAfterTeleportCm = FMath::Max(MaxErrorAfterTeleportCm, Pose.ErrorOffsetAtTickEnd.Size());
	}
	const int32 NumResimsForTeleport = Recorder.NumResims(OwnerWorld) - NumResimsBeforeTeleport;
	const double ErrorCm = BodyProbes::MeasureClientErrorNow(Fixture, Body, OwnerClient);
	LogValue(TEXT("ResimsForTeleport"), NumResimsForTeleport);
	LogValue(TEXT("MaxRenderErrorAfterTeleportCm"), MaxErrorAfterTeleportCm);
	LogValue(TEXT("OwnerErrorCm"), ErrorCm);
	Check(TEXT("TEL-01b.Script"), NumResimsForTeleport == 1 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("the owner took the teleport by %d resimulations (one expected) and is %.3f cm from the server's; tolerance %.1f cm"), NumResimsForTeleport, ErrorCm, ToleranceCm));
	Check(TEXT("TEL-01b.1"), MaxErrorAfterTeleportCm <= 1.0,
		FString::Printf(TEXT("the resimulation that takes a %.0f cm teleport leaves a render error of at most %.3f cm on the owner; none to decay expected (1 cm allowed)"), TeleportDistanceCm, MaxErrorAfterTeleportCm));

	Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
