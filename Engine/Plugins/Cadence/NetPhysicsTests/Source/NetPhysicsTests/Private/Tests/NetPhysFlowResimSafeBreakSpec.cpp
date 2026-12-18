// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.ResimSafe, the break events the game thread is told about: a joint that breaks and a geometry collection that breaks, with a resimulation across the break. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeBreakSpec, "Flow.ResimSafe", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How far the furthest piece of one reading of a collection is from the same piece in another, in cm; a large number when the two cannot be compared. */
	static double MeasurePieceError(const UE::NetPhysics::Tests::FNetPhysCollectionState& Left, const UE::NetPhysics::Tests::FNetPhysCollectionState& Right);
	/** One bit per piece that left the cluster it was built in. */
	static int32 GetReleasedMask(const UE::NetPhysics::Tests::FNetPhysCollectionState& State);
	/** SAF-08d and SAF-08e: the server breaks a collection, the owner hears of it and then resimulates across the step that broke its copy. bJudgeState false: the break events; true: what the owner shows of the collection after. */
	void RunCollectionBreak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeState);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	static constexpr int32 RequestedDepth = 6;
	/** Characterization of SAF-08c, from the first clean run: break events of one joint on the owner's game thread after a resimulation across the break. */
	static constexpr int32 PinnedJointBreaksAfterResim = 1;
	/** Characterization of SAF-08c, from the first clean run: the replay knocks the box although its joint is gone; how far that takes its velocity from the first pass and the box from the server's, and the resimulations it costs the owner. */
	static constexpr double PinnedReplayVelocityDifference = 3000.0;
	static constexpr double PinnedOwnerErrorAfterReplayCm = 900.0;
	static constexpr int32 PinnedOwnerResimsForJointBreak = 2;
	/** Characterization of SAF-08d, from the first clean run: break events of one collection of four pieces on the server's game thread, on a client's forward, and on the owner's after the resimulation. */
	static constexpr int32 PinnedCollectionBreaksOnServer = 4;
	static constexpr int32 PinnedCollectionBreaksOnClient = 3;
	static constexpr int32 PinnedCollectionBreaksOnOwnerAfterResim = 3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowResimSafeBreakSpec)

double FNetPhysFlowResimSafeBreakSpec::MeasurePieceError(const UE::NetPhysics::Tests::FNetPhysCollectionState& Left, const UE::NetPhysics::Tests::FNetPhysCollectionState& Right)
{
	if (!Left.bExists || !Right.bExists || Left.Pieces.Num() != Right.Pieces.Num() || Left.Pieces.Num() == 0)
	{
		return 1.0e9;
	}
	double MaxError = 0.0;
	for (int32 PieceIndex = 0; PieceIndex < Left.Pieces.Num(); ++PieceIndex)
	{
		MaxError = FMath::Max(MaxError, FVector::Dist(Left.Pieces[PieceIndex].Transform.GetLocation(), Right.Pieces[PieceIndex].Transform.GetLocation()));
	}
	return MaxError;
}

int32 FNetPhysFlowResimSafeBreakSpec::GetReleasedMask(const UE::NetPhysics::Tests::FNetPhysCollectionState& State)
{
	int32 Mask = 0;
	for (int32 PieceIndex = 0; PieceIndex < State.Pieces.Num() && PieceIndex < 30; ++PieceIndex)
	{
		Mask |= State.Pieces[PieceIndex].bReleased ? (1 << PieceIndex) : 0;
	}
	return Mask;
}

void FNetPhysFlowResimSafeBreakSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("SAF-08c Constraint-break event across a resim"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FVector Start(0.0, 0.0, 300.0);
			const FNetPhysBodyParams BoxParams = FNetPhysSafeScene::MakeFloatingBodyParams(Start);
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&BoxParams, 1), Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Box = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

			/** A joint holds the floating box to the world on every machine, as a map has it, and breaks at a force of 1000000. */
			FNetPhysJointParams JointParams;
			JointParams.Body = Box;
			JointParams.Location = Start;
			JointParams.LinearBreakForce = 1000000.0f;
			int32 NumJoints = 0;
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				NumJoints += Host.AddJoint(WorldIndex, JointParams) == 0 ? 1 : 0;
				Host.StartCountingJointBreaks(WorldIndex, 0);
			}
			if (!Check(TEXT("SAF-08c.Joint"), NumJoints == Fixture.NumWorlds(), FString::Printf(TEXT("%d of %d worlds made the joint"), NumJoints, Fixture.NumWorlds())))
			{
				return;
			}
			Scene.Tick(10);

			/** Every machine knocks the box on the tick of one server frame, hard enough to break its joint: nothing diverges by itself. */
			const double KnockSpeed = 3000.0;
			const int32 BreakFrame = Scene.PickFutureServerFrame(8);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Scene.At(WorldIndex, BreakFrame, [this, Box, WorldIndex, KnockSpeed]()
				{
					Fixture.GetHost().AddBodyImpulse(Box, WorldIndex, FVector(0.0, 0.0, -KnockSpeed));
				});
			}
			const bool bReached = Scene.TickUntilUpcoming(OwnerWorld, BreakFrame + 4);
			const int32 NumOwnerBreaksForward = Host.GetNumJointBreakEvents(OwnerWorld, 0);
			const bool bOwnerBrokenForward = Host.IsJointBroken(OwnerWorld, 0);
			const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
			FNetPhysResimRow Resim;
			const bool bResimRan = bReached && Scene.RunRequestedResim(Box, OwnerClient, RequestedDepth, Resim);
			if (!Check(TEXT("SAF-08c.Resim"), bResimRan && Resim.StartServerFrame <= BreakFrame && Resim.StartServerFrame + Resim.NumSteps > BreakFrame,
				FString::Printf(TEXT("the owner replayed %d steps from server frame %d, across the knock on frame %d"), Resim.NumSteps, Resim.StartServerFrame, BreakFrame)))
			{
				return;
			}
			const int32 NumOwnerBreaksAfterResim = Host.GetNumJointBreakEvents(OwnerWorld, 0);
			const FNetPhysPassDifference ReplayDifference = Scene.MeasurePassDifference(OwnerWorld, Box, Resim.StartServerFrame, Resim.StartServerFrame + Resim.NumSteps - 1);
			Scene.TickServerSteps(60);

			const int32 NumServerBreaks = Host.GetNumJointBreakEvents(FNetPhysFixture::ServerWorldIndex, 0);
			const int32 NumOwnerBreaks = Host.GetNumJointBreakEvents(OwnerWorld, 0);
			const int32 NumObserverBreaks = Host.GetNumJointBreakEvents(ObserverWorld, 0);
			const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Box.Index);
			int32 NumFramesAfterResim = 0;
			int32 NumFramesAtEnd = 0;
			const double OwnerErrorAfterResimCm = Scene.MeasureErrorCm(OwnerClient, Box, Resim.StartServerFrame + Resim.NumSteps, Resim.StartServerFrame + Resim.NumSteps + 20, NumFramesAfterResim);
			const double OwnerErrorAtEndCm = Scene.MeasureErrorCm(OwnerClient, Box, LatestServerFrame - 10, LatestServerFrame, NumFramesAtEnd);
			FNetPhysStateRow ServerRow;
			const bool bServerRowFound = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Box.Index, LatestServerFrame, ENetPhysPass::Last, ServerRow);
			LogValue(TEXT("ServerBreaks"), NumServerBreaks);
			LogValue(TEXT("ObserverBreaks"), NumObserverBreaks);
			LogValue(TEXT("OwnerBreaksForward"), NumOwnerBreaksForward);
			LogValue(TEXT("OwnerBreaksAfterResim"), NumOwnerBreaksAfterResim);
			LogValue(TEXT("OwnerBreaks"), NumOwnerBreaks);
			LogValue(TEXT("OwnerJointBrokenForward"), bOwnerBrokenForward ? 1.0 : 0.0);
			LogValue(TEXT("ServerJointBroken"), Host.IsJointBroken(FNetPhysFixture::ServerWorldIndex, 0) ? 1.0 : 0.0);
			LogValue(TEXT("OwnerJointBroken"), Host.IsJointBroken(OwnerWorld, 0) ? 1.0 : 0.0);
			LogValue(TEXT("ObserverJointBroken"), Host.IsJointBroken(ObserverWorld, 0) ? 1.0 : 0.0);
			LogValue(TEXT("OwnerResims"), NumOwnerResims);
			LogValue(TEXT("ReplayPassDifferenceCm"), ReplayDifference.PositionCm);
			LogValue(TEXT("ReplayPassDifferenceCmPerSecond"), ReplayDifference.VelocityCmPerSecond);
			LogValue(TEXT("OwnerErrorAfterResimCm"), OwnerErrorAfterResimCm);
			LogValue(TEXT("OwnerErrorAtEndCm"), OwnerErrorAtEndCm);
			LogValue(TEXT("ServerBoxOffStartCm"), bServerRowFound ? FVector::Dist(ServerRow.Position, Start) : -1.0);
			Check(TEXT("SAF-08c.1"), NumServerBreaks == 1 && NumObserverBreaks == 1 && NumOwnerBreaksForward == 1,
				FString::Printf(TEXT("forward, the one break reached the game thread as %d break events on the server, %d on the observer and %d on the owner before its resimulation (one each expected)"), NumServerBreaks, NumObserverBreaks, NumOwnerBreaksForward));
			/** Characterization: what the owner's game thread has been told after a resimulation across the frame its joint broke on. */
			Check(TEXT("SAF-08c.2"), NumOwnerBreaksAfterResim == PinnedJointBreaksAfterResim && NumOwnerBreaks == PinnedJointBreaksAfterResim,
				FString::Printf(TEXT("after the resimulation across the break the owner's game thread has had %d break events for it, %d by the end (pinned %d; one is the goal)"), NumOwnerBreaksAfterResim, NumOwnerBreaks, PinnedJointBreaksAfterResim));
			/** Characterization: the joint is not put back for the replay, so the replayed knock moves the box it no longer holds. */
			Check(TEXT("SAF-08c.3"), FMath::IsNearlyEqual(ReplayDifference.VelocityCmPerSecond, PinnedReplayVelocityDifference, 1.0) && NumFramesAfterResim > 0 && FMath::IsNearlyEqual(OwnerErrorAfterResimCm, PinnedOwnerErrorAfterReplayCm, 1.0) && NumOwnerResims == PinnedOwnerResimsForJointBreak,
				FString::Printf(TEXT("the replay left the owner's box %.1f cm/s and %.2f cm off its first pass (pinned %.0f cm/s: the whole knock), the box was %.2f cm off the server's in the 20 frames after (pinned %.0f cm) and the owner ran %d resimulations in all (pinned %d)"),
					ReplayDifference.VelocityCmPerSecond, ReplayDifference.PositionCm, PinnedReplayVelocityDifference, OwnerErrorAfterResimCm, PinnedOwnerErrorAfterReplayCm, NumOwnerResims, PinnedOwnerResimsForJointBreak));
			Check(TEXT("SAF-08c.4"), NumFramesAtEnd > 0 && OwnerErrorAtEndCm <= ToleranceCm,
				FString::Printf(TEXT("two seconds on the owner's box is %.4f cm from the server's (tolerance %.1f cm)"), OwnerErrorAtEndCm, ToleranceCm));

			RecorderHash.Add(NumServerBreaks + 10 * NumObserverBreaks + 100 * NumOwnerBreaksForward + 1000 * NumOwnerBreaks);
			Recorder.AddRowsToHash(RecorderHash, BreakFrame);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-08d Collection-break event across a resim"), [this, Context]()
		{
			RunCollectionBreak(Context, TEXT("SAF-08d"), /*bJudgeState*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("SAF-08e A collection that broke is shown broken where the server has it after a resim across the break"), [this, Context]()
		{
			RunCollectionBreak(Context, TEXT("SAF-08e"), /*bJudgeState*/ true);
		}, ENetPhysHostCapability::Body);
	});
}

void FNetPhysFlowResimSafeBreakSpec::RunCollectionBreak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeState)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysSafeScene Scene(Fixture);
	TArray<FNetPhysBodyId> Bodies;
	/** A floating body far from the collection: the resimulation is requested on its behalf. */
	const FNetPhysBodyParams WitnessParams = FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 800.0, 300.0));
	if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&WitnessParams, 1), Bodies, [](IHost& FloorHost) { FloorHost.SpawnFloor(0.0f); }))
	{
		return;
	}
	const FNetPhysBodyId Witness = Bodies[0];
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);

	/** A collection of four pieces resting on the floor, its actor in Resimulation mode on every machine. */
	FNetPhysCollectionParams CollectionParams;
	CollectionParams.Location = FVector(0.0, 0.0, 25.0);
	const FNetPhysCollectionId Collection = Host.SpawnCollection(CollectionParams);
	int32 NumWorldsWithCollection = 0;
	for (int32 FrameIndex = 0; FrameIndex < 120 && NumWorldsWithCollection < Fixture.NumWorlds(); ++FrameIndex)
	{
		Scene.Tick(1);
		NumWorldsWithCollection = 0;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState State = Host.GetCollectionState(Collection, WorldIndex);
			NumWorldsWithCollection += (State.bExists && State.bHasPhysicsState && State.Pieces.Num() == CollectionParams.NumPieces && !State.bRootBroken) ? 1 : 0;
		}
	}
	if (!Check(*FString::Printf(TEXT("%s.Collection"), Id), NumWorldsWithCollection == Fixture.NumWorlds(), FString::Printf(TEXT("%d of %d worlds have the collection whole, with its physics state"), NumWorldsWithCollection, Fixture.NumWorlds())))
	{
		return;
	}
	Scene.Tick(10);

	/** The server alone strains every piece past its threshold on one server frame: a client cannot break its copy, it is told of the break by the collection's replication. */
	const int32 StrainFrame = Scene.PickFutureServerFrame(8);
	const FVector Centre = CollectionParams.Location;
	Scene.At(FNetPhysFixture::ServerWorldIndex, StrainFrame, [this, Collection, Centre]()
	{
		Fixture.GetHost().ApplyCollectionStrain(Collection, FNetPhysFixture::ServerWorldIndex, Centre, 1000.0f, 1.0e7f);
	});

	/** Tick until the owner's game thread hears of the break: the step that broke its copy is one of the few before. */
	int32 OwnerHeardFrame = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 120 && OwnerHeardFrame == INDEX_NONE; ++FrameIndex)
	{
		Scene.Tick(1);
		OwnerHeardFrame = Host.GetCollectionState(Collection, OwnerWorld).NumBreakEvents > 0 ? Fixture.GetUpcomingServerFrame(OwnerWorld) : INDEX_NONE;
	}
	Scene.Tick(1);
	const FNetPhysCollectionState OwnerForward = Host.GetCollectionState(Collection, OwnerWorld);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	FNetPhysResimRow Resim;
	const bool bResimRan = OwnerHeardFrame != INDEX_NONE && Scene.RunRequestedResim(Witness, OwnerClient, RequestedDepth, Resim);
	if (!Check(*FString::Printf(TEXT("%s.Resim"), Id), bResimRan && Resim.StartServerFrame <= OwnerHeardFrame - 3 && Resim.StartServerFrame + Resim.NumSteps >= OwnerHeardFrame,
		FString::Printf(TEXT("the owner's game thread heard of the break before it simulated server frame %d (the server strained on frame %d) and the owner then replayed %d steps from server frame %d; a replay from three frames before it heard or earlier, up to the frame it heard on, expected"),
			OwnerHeardFrame, StrainFrame, Resim.NumSteps, Resim.StartServerFrame)))
	{
		return;
	}
	const FNetPhysCollectionState OwnerAfterResim = Host.GetCollectionState(Collection, OwnerWorld);
	const FNetPhysCollectionPhysicsState OwnerPhysicsAfterResim = Host.GetCollectionPhysicsState(Collection, OwnerWorld);
	Scene.TickServerSteps(60);

	const FNetPhysCollectionState ServerState = Host.GetCollectionState(Collection, FNetPhysFixture::ServerWorldIndex);
	const FNetPhysCollectionState OwnerState = Host.GetCollectionState(Collection, OwnerWorld);
	const FNetPhysCollectionState ObserverState = Host.GetCollectionState(Collection, ObserverWorld);
	const double OwnerErrorCm = MeasurePieceError(ServerState, OwnerState);
	const double ObserverErrorCm = MeasurePieceError(ServerState, ObserverState);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const FNetPhysCollectionPhysicsState ServerPhysics = Host.GetCollectionPhysicsState(Collection, FNetPhysFixture::ServerWorldIndex);
	const FNetPhysCollectionPhysicsState OwnerPhysics = Host.GetCollectionPhysicsState(Collection, OwnerWorld);
	LogValue(TEXT("ServerPhysicsRootDisabled"), ServerPhysics.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPhysicsRootDisabledAfterResim"), OwnerPhysicsAfterResim.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPhysicsRootContactsAfterResim"), OwnerPhysicsAfterResim.NumRootContacts);
	LogValue(TEXT("OwnerPhysicsRootDisabled"), OwnerPhysics.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPhysicsRootContacts"), OwnerPhysics.NumRootContacts);
	LogValue(TEXT("OwnerHeardFrameAfterStrain"), OwnerHeardFrame - StrainFrame);
	LogValue(TEXT("ResimStartAfterStrain"), Resim.StartServerFrame - StrainFrame);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("ServerBreaks"), ServerState.NumBreakEvents);
	LogValue(TEXT("ObserverBreaks"), ObserverState.NumBreakEvents);
	LogValue(TEXT("OwnerBreaksForward"), OwnerForward.NumBreakEvents);
	LogValue(TEXT("OwnerBreaksAfterResim"), OwnerAfterResim.NumBreakEvents);
	LogValue(TEXT("OwnerBreaks"), OwnerState.NumBreakEvents);
	LogValue(TEXT("OwnerRootBrokenForward"), OwnerForward.bRootBroken ? 1.0 : 0.0);
	LogValue(TEXT("OwnerRootBrokenAfterResim"), OwnerAfterResim.bRootBroken ? 1.0 : 0.0);
	LogValue(TEXT("OwnerRootSimulatedAfterResim"), OwnerAfterResim.bRootActive ? 1.0 : 0.0);
	LogValue(TEXT("OwnerReleasedMaskAfterResim"), GetReleasedMask(OwnerAfterResim));
	LogValue(TEXT("OwnerPiecesSimulatedAfterResim"), OwnerAfterResim.NumActive());
	LogValue(TEXT("OwnerPieceMoveInResimCm"), MeasurePieceError(OwnerForward, OwnerAfterResim));
	LogValue(TEXT("ServerRootBroken"), ServerState.bRootBroken ? 1.0 : 0.0);
	LogValue(TEXT("OwnerRootBroken"), OwnerState.bRootBroken ? 1.0 : 0.0);
	LogValue(TEXT("OwnerRootSimulated"), OwnerState.bRootActive ? 1.0 : 0.0);
	LogValue(TEXT("ObserverRootBroken"), ObserverState.bRootBroken ? 1.0 : 0.0);
	LogValue(TEXT("ServerReleasedMask"), GetReleasedMask(ServerState));
	LogValue(TEXT("OwnerReleasedMask"), GetReleasedMask(OwnerState));
	LogValue(TEXT("ObserverReleasedMask"), GetReleasedMask(ObserverState));
	LogValue(TEXT("OwnerPiecesSimulated"), OwnerState.NumActive());
	LogValue(TEXT("ObserverPiecesSimulated"), ObserverState.NumActive());
	LogValue(TEXT("OwnerPieceErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverPieceErrorCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	if (!bJudgeState)
	{
		/** Characterization: the break events one break of the collection gives the game thread, on the server, on a client forward, and on the owner after a resimulation across the step that broke its copy. */
		Check(*FString::Printf(TEXT("%s.1"), Id), ServerState.NumBreakEvents == PinnedCollectionBreaksOnServer && OwnerForward.NumBreakEvents == PinnedCollectionBreaksOnClient && ObserverState.NumBreakEvents == PinnedCollectionBreaksOnClient,
			FString::Printf(TEXT("forward, the break of a collection into its %d pieces reached the game thread as %d break events on the server (pinned %d), %d on the owner before its resimulation and %d on the observer (pinned %d each; as many as on the server is the goal)"),
				CollectionParams.NumPieces, ServerState.NumBreakEvents, PinnedCollectionBreaksOnServer, OwnerForward.NumBreakEvents, ObserverState.NumBreakEvents, PinnedCollectionBreaksOnClient));
		Check(*FString::Printf(TEXT("%s.2"), Id), OwnerAfterResim.NumBreakEvents == PinnedCollectionBreaksOnOwnerAfterResim && OwnerState.NumBreakEvents == PinnedCollectionBreaksOnOwnerAfterResim,
			FString::Printf(TEXT("after the resimulation across the break the owner's game thread has had %d break events for it, %d by the end (pinned %d; as many as before the resimulation is the goal)"),
				OwnerAfterResim.NumBreakEvents, OwnerState.NumBreakEvents, PinnedCollectionBreaksOnOwnerAfterResim));
	}
	else
	{
		Check(*FString::Printf(TEXT("%s.1"), Id), ServerState.bRootBroken && ServerState.NumReleased() == CollectionParams.NumPieces && ObserverState.bRootBroken && GetReleasedMask(ObserverState) == GetReleasedMask(ServerState) && ObserverErrorCm <= ToleranceCm,
			FString::Printf(TEXT("two seconds on the server's collection is %s with %d of %d pieces released, and the observer, which did not resimulate, shows it %s with the pieces 0x%x released, %.3f cm from the server's at most (broken into all its pieces on both, within %.1f cm expected)"),
				ServerState.bRootBroken ? TEXT("broken") : TEXT("whole"), ServerState.NumReleased(), CollectionParams.NumPieces, ObserverState.bRootBroken ? TEXT("broken") : TEXT("whole"), GetReleasedMask(ObserverState), ObserverErrorCm, ToleranceCm));
		Check(*FString::Printf(TEXT("%s.2"), Id), OwnerForward.bRootBroken && OwnerAfterResim.bRootBroken && OwnerState.bRootBroken == ServerState.bRootBroken && GetReleasedMask(OwnerState) == GetReleasedMask(ServerState) && OwnerErrorCm <= ToleranceCm,
			FString::Printf(TEXT("the owner showed the collection %s before its resimulation across the break, %s right after it and %s two seconds on, with the pieces 0x%x released, %.3f cm from the server's at most (broken throughout as on the server, within %.1f cm expected); the owner ran %d resimulations in all"),
				OwnerForward.bRootBroken ? TEXT("broken") : TEXT("whole"), OwnerAfterResim.bRootBroken ? TEXT("broken") : TEXT("whole"), OwnerState.bRootBroken ? TEXT("broken") : TEXT("whole"), GetReleasedMask(OwnerState), OwnerErrorCm, ToleranceCm, NumOwnerResims));
		const bool bOwnerRootOut = OwnerPhysicsAfterResim.bValid && OwnerPhysicsAfterResim.bRootDisabled && OwnerPhysicsAfterResim.NumRootContacts == 0 && OwnerPhysics.bValid && OwnerPhysics.bRootDisabled && OwnerPhysics.NumRootContacts == 0;
		Check(*FString::Printf(TEXT("%s.3"), Id), ServerPhysics.bValid && ServerPhysics.bRootDisabled && bOwnerRootOut,
			FString::Printf(TEXT("on the physics thread the cluster of the broken collection is %s the simulation on the server; on the owner it is %s it with %d contacts right after the resimulation across the break, and %s it with %d contacts two seconds on (out of it, with no contact, throughout expected)"),
				ServerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysicsAfterResim.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysicsAfterResim.NumRootContacts, OwnerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysics.NumRootContacts));
	}

	RecorderHash.Add(ServerState.NumBreakEvents + 100 * OwnerForward.NumBreakEvents + 10000 * OwnerState.NumBreakEvents);
	RecorderHash.Add(ObserverState.NumBreakEvents + 100 * GetReleasedMask(OwnerState) + 10000 * GetReleasedMask(ServerState) + 1000000 * (OwnerState.bRootBroken ? 1 : 0));
	Recorder.AddRowsToHash(RecorderHash, StrainFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
