// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.Life: bodies and pawns that appear, disappear, change hands or change their physics state while the flow runs. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLifeSpec, "Flow.Life", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** The newest row a world recorded of a body; false without one. */
	bool GetLatestRow(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const;
	/** The largest distance between a client's newest belief and the server's over the last NumFrames server frames. */
	double MeasureSettledErrorCm(int32 ClientIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, int32& OutNumFrames) const;
	/** The distance between what the game threads of one client and of the server show of a body now; negative when one of them has no body. */
	double MeasureShownDistanceCm(int32 ClientIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body);
	int32 CountClientResims() const;
	/** Ticks until the body exists, or is gone, in every world; returns the frames it took, INDEX_NONE when it did not happen within MaxFrames. */
	int32 TickUntilExistence(UE::NetPhysics::Tests::FNetPhysBodyId Body, bool bExists, int32 MaxFrames);
	/** A body resting on the floor. */
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeRestingBodyParams(double X, double Y) const;
	/** Takes a pooled body out of use in one world (no simulation, no collision) or puts it into use again. */
	void SetPooledBodyInUse(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, bool bInUse);

	/** LIF-02 for one data model of the pawn. */
	void RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, ENetPhysPawnModel Model);
	enum class EPickUpChecks : uint8
	{
		All,
		/** Everything but where the clients show the item while it is carried. */
		WithoutClientsWhileCarried,
		/** Only where the clients show the item while it is carried. */
		ClientsWhileCarriedOnly,
	};

	/** LIF-04: the pawn carries a body that is attached without simulating, or welded while it simulates. */
	void RunPickUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bWeld, EPickUpChecks Checks);
	/** LIF-03: eight uses of a pooled body at two places; the server moves it to the place of its next use when it goes into the pool, or in the frame it puts it into use. */
	void RunPooledBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMovedWhenPooled);
	/** LIF-08: a body with a per-actor resimulation threshold of 30 cm whose particle is destroyed and created again on every machine. */
	void RunParticleRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bByCollisionToggle);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** LIF-07: where a prop that fell after its physics was turned on comes to rest on a client against the server; 2.44 cm in the first clean run, times 1.5. */
	static constexpr double DroppedPropToleranceCm = 3.7;
	/** Characterization of LIF-06, from the first clean run: whether the pawn of a client that left is still on the server. */
	static constexpr bool bPinnedPawnOutlivesOwner = false;
	/** Characterization of LIF-09, from the first clean run: whether a write made in the first frame of a body shows in its velocity. */
	static constexpr bool bPinnedServerImpulseAtSpawnApplied = true;
	static constexpr bool bPinnedClientImpulseAtFirstSightApplied = true;
	static constexpr bool bPinnedClientVelocityAtFirstSightApplied = true;
	static constexpr bool bPinnedServerVelocityAfterRecreateApplied = true;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLifeSpec)

void FNetPhysFlowLifeSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("LIF-01 Server spawns and destroys replicated bodies during play"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { MakeRestingBodyParams(0.0, 0.0) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();

			/** Two bodies spawned while the flow runs: one at rest on the floor, one that drifts at 200 cm/s from its first frame. */
			FNetPhysBodyParams MovingParams = FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, -400.0, 300.0));
			MovingParams.LinearVelocity = FVector(200.0, 0.0, 0.0);
			const FNetPhysBodyId AtRest = Host.SpawnBody(MakeRestingBodyParams(0.0, 400.0));
			const FNetPhysBodyId Moving = Host.SpawnBody(MovingParams);
			const int32 NumFramesUntilAtRestExists = TickUntilExistence(AtRest, /*bExists*/ true, 60);
			const int32 NumFramesUntilMovingExists = TickUntilExistence(Moving, /*bExists*/ true, 60);
			LogValue(TEXT("FramesUntilOnClients"), NumFramesUntilAtRestExists);
			Check(TEXT("LIF-01.1"), NumFramesUntilAtRestExists != INDEX_NONE && NumFramesUntilMovingExists != INDEX_NONE,
				FString::Printf(TEXT("both clients have the two bodies the server spawned during play within 60 frames (%d frames for the one at rest)"), NumFramesUntilAtRestExists));
			Scene.TickServerSteps(120);

			FNetPhysStateRow ServerMovingRow;
			const bool bDrifts = GetLatestRow(FNetPhysFixture::ServerWorldIndex, Moving, ServerMovingRow) && ServerMovingRow.Position.X > 500.0;
			double MaxErrorCm = 0.0;
			int32 MinNumFrames = MAX_int32;
			for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
			{
				int32 NumAtRestFrames = 0;
				int32 NumMovingFrames = 0;
				MaxErrorCm = FMath::Max(MaxErrorCm, MeasureSettledErrorCm(ClientIndex, AtRest, 20, NumAtRestFrames));
				MaxErrorCm = FMath::Max(MaxErrorCm, MeasureSettledErrorCm(ClientIndex, Moving, 20, NumMovingFrames));
				MinNumFrames = FMath::Min3(MinNumFrames, NumAtRestFrames, NumMovingFrames);
			}
			LogValue(TEXT("ErrorCm"), MaxErrorCm);
			Check(TEXT("LIF-01.2"), bDrifts && MinNumFrames > 0 && MaxErrorCm <= ToleranceCm,
				FString::Printf(TEXT("four seconds on, the drifting body is at x %.1f on the server and both clients have both bodies at most %.3f cm from the server's at the same frames; tolerance %.1f cm"), ServerMovingRow.Position.X, MaxErrorCm, ToleranceCm));

			Host.DestroyBody(AtRest);
			Host.DestroyBody(Moving);
			const int32 NumFramesUntilAtRestGone = TickUntilExistence(AtRest, /*bExists*/ false, 60);
			const int32 NumFramesUntilMovingGone = TickUntilExistence(Moving, /*bExists*/ false, 60);
			LogValue(TEXT("FramesUntilGoneOnClients"), NumFramesUntilAtRestGone);
			Check(TEXT("LIF-01.3"), NumFramesUntilAtRestGone != INDEX_NONE && NumFramesUntilMovingGone != INDEX_NONE,
				FString::Printf(TEXT("both clients have destroyed the two bodies within 60 frames of the server destroying them (%d frames for the one at rest)"), NumFramesUntilAtRestGone));

			/** Cleaned up: nothing of the destroyed bodies is simulated any more, and the body that was there all along is untouched. */
			int32 LatestRowFrames[3] = { 0, 0, 0 };
			for (int32 WorldIndex = 0; WorldIndex < FMath::Min(Fixture.NumWorlds(), 3); ++WorldIndex)
			{
				LatestRowFrames[WorldIndex] = Recorder.GetLatestServerFrame(WorldIndex, Moving.Index);
			}
			const int32 NumResimsBefore = CountClientResims();
			Scene.TickServerSteps(30);
			bool bRowsStopped = true;
			for (int32 WorldIndex = 0; WorldIndex < FMath::Min(Fixture.NumWorlds(), 3); ++WorldIndex)
			{
				bRowsStopped &= Recorder.GetLatestServerFrame(WorldIndex, Moving.Index) == LatestRowFrames[WorldIndex];
			}
			int32 NumFirstBodyFrames = 0;
			const double FirstBodyErrorCm = MeasureSettledErrorCm(OwnerClient, Bodies[0], 20, NumFirstBodyFrames);
			const int32 NumResimsAfter = CountClientResims() - NumResimsBefore;
			Check(TEXT("LIF-01.4"), bRowsStopped && NumFirstBodyFrames > 0 && FirstBodyErrorCm <= ToleranceCm && NumResimsAfter == 0,
				FString::Printf(TEXT("after the destroy no world simulates the bodies any more (%d), the body that stayed is at most %.3f cm from the server's on the owner, and the clients resimulated %d times in the second after (none expected)"),
					bRowsStopped ? 1 : 0, FirstBodyErrorCm, NumResimsAfter));

			/** The first states of a body whose physics starts while it moves are applied by the measured ping, which no run repeats: its client rows stay out of the hash. */
			Recorder.AddRowsToHash(RecorderHash, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Bodies[0].Index), MakeArrayView(&Moving.Index, 1));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-02a Late joiner into a moving scene with a pawn"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("LIF-02a"), ENetPhysPawnModel::Legacy);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-02b Late joiner into a moving scene with a pawn on the payload model"), [this, Context]()
		{
			RunLateJoiner(Context, TEXT("LIF-02b"), ENetPhysPawnModel::Payload);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-04a Pawn picks up a body by attaching it, drops it"), [this, Context]()
		{
			RunPickUp(Context, TEXT("LIF-04a"), /*bWeld*/ false, EPickUpChecks::All);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-04b Pawn picks up a body by welding it, drops it"), [this, Context]()
		{
			RunPickUp(Context, TEXT("LIF-04b"), /*bWeld*/ true, EPickUpChecks::WithoutClientsWhileCarried);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-04c A body welded to a pawn is where the server has it on the clients"), [this, Context]()
		{
			RunPickUp(Context, TEXT("LIF-04c"), /*bWeld*/ true, EPickUpChecks::ClientsWhileCarriedOnly);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-05 Owner of a non-pawn predicted actor changes at runtime"), [this, Context]()
		{
			if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			Host.SpawnFloor(0.0f);
			FNetPhysPawnParams ActorParams;
			ActorParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
			ActorParams.OwnerClient = OwnerClient;
			ActorParams.bIsPawn = false;
			const FNetPhysBodyId Actor = Host.SpawnPawn(ActorParams);
			if (!Check(TEXT("LIF-05.Actor"), Actor.IsValid(), TEXT("the host builds an actor that is no pawn, with a drive, owned by the first client's player")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			const bool bFirstOwnerControls = Fixture.TickUntil([this, Actor, OwnerWorld]() { return Fixture.GetHost().GetPawnStatus(Actor, OwnerWorld).bIsLocallyControlled; }, 120);
			const bool bObserverControlsBefore = Host.GetPawnStatus(Actor, ObserverWorld).bIsLocallyControlled;
			if (!Check(TEXT("LIF-05.1"), bFirstOwnerControls && !bObserverControlsBefore, FString::Printf(TEXT("before the change the first owner controls the actor locally (%d) and the other client does not (%d)"), bFirstOwnerControls ? 1 : 0, bObserverControlsBefore ? 1 : 0)))
			{
				return;
			}
			Host.SetPawnMoveInputInWorld(Actor, OwnerWorld, FVector2D(0.5, 0.0));
			Fixture.TickFrames(30);
			Host.SetPawnMoveInputInWorld(Actor, OwnerWorld, FVector2D::ZeroVector);
			Fixture.TickFrames(45);

			/** The server gives the actor to the other client's player. */
			const int32 ChangeFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Host.SetBodyOwner(Actor, ObserverClient);
			int32 NumFramesUntilChanged = INDEX_NONE;
			for (int32 FrameIndex = 1; FrameIndex <= 60 && NumFramesUntilChanged == INDEX_NONE; ++FrameIndex)
			{
				Fixture.TickFrames(1);
				const bool bChanged = Host.GetPawnStatus(Actor, ObserverWorld).bIsLocallyControlled && !Host.GetPawnStatus(Actor, OwnerWorld).bIsLocallyControlled;
				NumFramesUntilChanged = bChanged ? FrameIndex : INDEX_NONE;
			}
			LogValue(TEXT("FramesUntilControlChanged"), NumFramesUntilChanged);
			Check(TEXT("LIF-05.2"), NumFramesUntilChanged != INDEX_NONE, FString::Printf(TEXT("within 60 frames of the change the new owner controls the actor locally and the old owner does not (%d frames)"), NumFramesUntilChanged));
			Fixture.TickFrames(20);

			/** The new owner drives the other way for a second. */
			Host.SetPawnMoveInputInWorld(Actor, ObserverWorld, FVector2D(-0.5, 0.0));
			Fixture.TickFrames(30);
			const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
			const int32 FromFrame = ToFrame - 14;
			Host.SetPawnMoveInputInWorld(Actor, ObserverWorld, FVector2D::ZeroVector);
			Fixture.TickPhysicsFrames(120);

			const TArray<FNetPhysPawnCallbackRow> ServerRows = Host.GetPawnCallbackRows(Actor, FNetPhysFixture::ServerWorldIndex);
			const TArray<FNetPhysPawnCallbackRow> NewOwnerRows = Host.GetPawnCallbackRows(Actor, ObserverWorld);
			const TArray<FNetPhysPawnCallbackRow> OldOwnerRows = Host.GetPawnCallbackRows(Actor, OwnerWorld);
			const FNetPhysInputComparison Comparison = CompareAppliedInputs(ServerRows, NewOwnerRows, FromFrame, ToFrame);
			int32 NumNewOwnerInputsApplied = 0;
			for (int32 RowIndex = 0; RowIndex < ServerRows.Num(); ++RowIndex)
			{
				const FNetPhysPawnCallbackRow& Row = ServerRows[RowIndex];
				NumNewOwnerInputsApplied += (Row.Kind == ENetPhysPawnCallback::ApplyInput && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame && Row.Value == -0.5f) ? 1 : 0;
			}
			LogValue(TEXT("NewOwnerInputsApplied"), NumNewOwnerInputsApplied);
			Check(TEXT("LIF-05.3"), Comparison.NumServerFrames == 15 && Comparison.NumEqual == 15 && NumNewOwnerInputsApplied == 15,
				FString::Printf(TEXT("the new owner predicts: over server frames %d to %d the server applied an input on %d frames, %d of them the input the new owner built for the frame and %d the new owner's move (15 each expected; %d another value, %d the new owner built nothing for)"),
					FromFrame, ToFrame, Comparison.NumServerFrames, Comparison.NumEqual, NumNewOwnerInputsApplied, Comparison.NumDifferent, Comparison.NumWithoutOwnerInput));

			int32 NumOldOwnerInputsBuiltAfter = 0;
			for (int32 RowIndex = 0; RowIndex < OldOwnerRows.Num(); ++RowIndex)
			{
				const FNetPhysPawnCallbackRow& Row = OldOwnerRows[RowIndex];
				NumOldOwnerInputsBuiltAfter += (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && Row.ServerFrame > ChangeFrame + 60) ? 1 : 0;
			}
			int32 NumOldOwnerFrames = 0;
			int32 NumNewOwnerFrames = 0;
			const double OldOwnerErrorCm = MeasureSettledErrorCm(OwnerClient, Actor, 20, NumOldOwnerFrames);
			const double NewOwnerErrorCm = MeasureSettledErrorCm(ObserverClient, Actor, 20, NumNewOwnerFrames);
			LogValue(TEXT("OldOwnerInputsBuiltAfter"), NumOldOwnerInputsBuiltAfter);
			LogValue(TEXT("OldOwnerErrorCm"), OldOwnerErrorCm);
			LogValue(TEXT("NewOwnerErrorCm"), NewOwnerErrorCm);
			Check(TEXT("LIF-05.4"), NumOldOwnerInputsBuiltAfter == 0 && NumOldOwnerFrames > 0 && NumNewOwnerFrames > 0 && OldOwnerErrorCm <= ToleranceCm && NewOwnerErrorCm <= ToleranceCm,
				FString::Printf(TEXT("the old owner is a proxy: it built %d inputs from two seconds after the change on (none expected); at rest it is at most %.3f cm and the new owner %.3f cm from the server; tolerance %.1f cm"),
					NumOldOwnerInputsBuiltAfter, OldOwnerErrorCm, NewOwnerErrorCm, ToleranceCm));

			RecorderHash.Add(Comparison.NumEqual);
			RecorderHash.Add(NumOldOwnerInputsBuiltAfter);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-06 Owning client disconnects"), [this, Context]()
		{
			if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			Host.SpawnFloor(0.0f);
			const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
			FNetPhysBodyParams DriftingParams = FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 500.0, 300.0));
			DriftingParams.LinearVelocity = FVector(100.0, 0.0, 0.0);
			const FNetPhysBodyId Drifting = Host.SpawnBody(DriftingParams);
			if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			Host.SetPawnMoveInput(Pawn, FVector2D(0.5, 0.0));
			Fixture.TickFrames(30);
			if (!Check(TEXT("LIF-06.Scene"), bControlled && Host.DoesBodyExist(Pawn, ObserverWorld), TEXT("the owner drives its pawn and the observer has it before the owner leaves")))
			{
				return;
			}

			/** The owner closes its connection while it drives. */
			const int32 DisconnectFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
			Fixture.DisconnectClient(OwnerClient);
			const bool bServerStepped = Fixture.TickPhysicsFrames(150);

			FNetPhysStateRow ServerDriftingRow;
			const bool bServerSimulates = bServerStepped && GetLatestRow(FNetPhysFixture::ServerWorldIndex, Drifting, ServerDriftingRow) && ServerDriftingRow.ServerFrame >= DisconnectFrame + 149;
			Check(TEXT("LIF-06.1"), bServerSimulates, FString::Printf(TEXT("the server went on for 150 steps after the owner left and simulates the drifting body on frame %d (left on frame %d)"), ServerDriftingRow.ServerFrame, DisconnectFrame));

			int32 NumDriftingFrames = 0;
			const double DriftingErrorCm = MeasureSettledErrorCm(ObserverClient, Drifting, 20, NumDriftingFrames);
			const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
			LogValue(TEXT("ObserverDriftingErrorCm"), DriftingErrorCm);
			LogValue(TEXT("ObserverResims"), NumObserverResims);
			Check(TEXT("LIF-06.2"), NumDriftingFrames > 0 && DriftingErrorCm <= ToleranceCm, FString::Printf(TEXT("five seconds on, the observer has the drifting body at most %.3f cm from the server's over %d frames; tolerance %.1f cm"), DriftingErrorCm, NumDriftingFrames, ToleranceCm));

			/** Characterization: what becomes of the pawn of the player that left; the observer has to agree with the server either way. */
			const bool bPawnOnServer = Host.DoesBodyExist(Pawn, FNetPhysFixture::ServerWorldIndex);
			const bool bPawnOnObserver = Host.DoesBodyExist(Pawn, ObserverWorld);
			int32 NumPawnFrames = 0;
			const double PawnErrorCm = bPawnOnServer ? MeasureSettledErrorCm(ObserverClient, Pawn, 20, NumPawnFrames) : 0.0;
			LogValue(TEXT("PawnOnServer"), bPawnOnServer ? 1 : 0);
			LogValue(TEXT("ObserverPawnErrorCm"), PawnErrorCm);
			Check(TEXT("LIF-06.3"), bPawnOnServer == bPinnedPawnOutlivesOwner && bPawnOnObserver == bPawnOnServer && PawnErrorCm <= ToleranceCm,
				FString::Printf(TEXT("the pawn of the player that left is on the server: %d (pinned %d) and on the observer: %d (the same expected); where it lives on, the observer has it at most %.3f cm from the server's"),
					bPawnOnServer ? 1 : 0, bPinnedPawnOutlivesOwner ? 1 : 0, bPawnOnObserver ? 1 : 0, PawnErrorCm));

			RecorderHash.Add(bPawnOnServer ? 1 : 0);
			RecorderHash.Add(NumObserverResims);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn);

		Case(TEXT("LIF-07 Physics turned on for a replicated actor at runtime"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			/** A prop: it does not simulate, hangs 300 cm above the floor and replicates in Default mode. */
			FNetPhysBodyParams PropParams;
			PropParams.Location = FVector(0.0, 0.0, 350.0);
			PropParams.bSimulatePhysics = false;
			PropParams.Mode = EPhysicsReplicationMode::Default;
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&PropParams, 1), Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
			{
				return;
			}
			const FNetPhysBodyId Prop = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			FNetPhysStateRow OwnerRowBefore;
			const bool bKinematicBefore = GetLatestRow(OwnerWorld, Prop, OwnerRowBefore) && OwnerRowBefore.bKinematic;

			/** The server makes it dynamic; every machine sets Resimulation then, which the engine does not replicate. */
			Fixture.ResetStatusSummaries();
			const int32 SwitchFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Host.SetBodySimulatePhysics(Prop, FNetPhysFixture::ServerWorldIndex, true);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Host.SetBodyMode(Prop, WorldIndex, EPhysicsReplicationMode::Resimulation);
			}
			int32 NumFramesUntilDynamic = INDEX_NONE;
			for (int32 FrameIndex = 1; FrameIndex <= 60 && NumFramesUntilDynamic == INDEX_NONE; ++FrameIndex)
			{
				Scene.Tick(1);
				FNetPhysStateRow OwnerRow;
				FNetPhysStateRow ObserverRow;
				const bool bBothDynamic = GetLatestRow(OwnerWorld, Prop, OwnerRow) && !OwnerRow.bKinematic && GetLatestRow(ObserverWorld, Prop, ObserverRow) && !ObserverRow.bKinematic;
				NumFramesUntilDynamic = bBothDynamic ? FrameIndex : INDEX_NONE;
			}
			LogValue(TEXT("FramesUntilDynamicOnClients"), NumFramesUntilDynamic);
			Check(TEXT("LIF-07.1"), bKinematicBefore && NumFramesUntilDynamic != INDEX_NONE,
				FString::Printf(TEXT("the prop was kinematic on the owner before (%d) and is dynamic on both clients within 60 frames of the server turning its physics on (%d frames)"), bKinematicBefore ? 1 : 0, NumFramesUntilDynamic));
			Scene.TickServerSteps(90);
			const int32 NumResimsBeforeSettled = CountClientResims();
			Scene.TickServerSteps(60);

			FNetPhysBodyStatus OwnerStatus;
			FNetPhysBodyStatus ObserverStatus;
			const bool bHasStatuses = Host.GetStatus(Prop, OwnerClient, OwnerStatus) && Host.GetStatus(Prop, ObserverClient, ObserverStatus);
			const FNetPhysBodyStatusSummary OwnerSummary = Fixture.GetStatusSummary(Prop, OwnerClient);
			LogValue(TEXT("OwnerFallbackReasonsSeen"), OwnerSummary.FallbackReasonsSeen);
			LogValue(TEXT("OwnerResultsSeen"), OwnerSummary.ResultsSeen);
			Check(TEXT("LIF-07.2"), bHasStatuses && OwnerStatus.bHasReplicationTarget && ObserverStatus.bHasReplicationTarget
				&& OwnerStatus.EffectiveMode == EPhysicsReplicationMode::Resimulation && ObserverStatus.EffectiveMode == EPhysicsReplicationMode::Resimulation
				&& OwnerStatus.LastResult == EPhysicsReplicationTargetResult::Applied && ObserverStatus.LastResult == EPhysicsReplicationTargetResult::Applied,
				FString::Printf(TEXT("the flow runs: both clients have a target for the prop, in Resimulation (owner %d, observer %d), last result Applied (owner %d, observer %d); fallback reasons seen on the owner since the switch: bits %u"),
					static_cast<int32>(OwnerStatus.EffectiveMode), static_cast<int32>(ObserverStatus.EffectiveMode), static_cast<int32>(OwnerStatus.LastResult), static_cast<int32>(ObserverStatus.LastResult), OwnerSummary.FallbackReasonsSeen));

			FNetPhysStateRow ServerRow;
			const bool bFell = GetLatestRow(FNetPhysFixture::ServerWorldIndex, Prop, ServerRow) && ServerRow.Position.Z < 60.0;
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = MeasureSettledErrorCm(OwnerClient, Prop, 20, NumOwnerFrames);
			const double ObserverErrorCm = MeasureSettledErrorCm(ObserverClient, Prop, 20, NumObserverFrames);
			const int32 NumResimsSettled = CountClientResims() - NumResimsBeforeSettled;
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			LogValue(TEXT("ClientResimsInLastTwoSeconds"), NumResimsSettled);
			Check(TEXT("LIF-07.3"), bFell && NumOwnerFrames > 0 && NumObserverFrames > 0 && OwnerErrorCm <= DroppedPropToleranceCm && ObserverErrorCm <= DroppedPropToleranceCm && NumResimsSettled == 0,
				FString::Printf(TEXT("the first states were handled: the prop fell to the floor on the server (z %.1f), the owner has it at most %.3f cm and the observer %.3f cm from it (ceiling %.1f cm), and the clients resimulated %d times in the last two seconds (none expected)"),
					ServerRow.Position.Z, OwnerErrorCm, ObserverErrorCm, DroppedPropToleranceCm, NumResimsSettled));

			/** The first states of a body whose physics starts while it moves are applied by the measured ping, which no run repeats: its client rows stay out of the hash. */
			Recorder.AddRowsToHash(RecorderHash, SwitchFrame, MakeArrayView(&Prop.Index, 1));
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody);

		Case(TEXT("LIF-08a Particle destroyed and recreated by a rebuild of the physics state"), [this, Context]()
		{
			RunParticleRecreated(Context, TEXT("LIF-08a"), /*bByCollisionToggle*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-08b Particle destroyed and recreated by a collision toggle"), [this, Context]()
		{
			RunParticleRecreated(Context, TEXT("LIF-08b"), /*bByCollisionToggle*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-09 Game-thread write in the first frames of a body"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			const FNetPhysBodyParams BodyParams[] = { FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 0.0, 300.0)) };
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), BodyParams, Bodies, [](IHost&) {}))
			{
				return;
			}
			const FNetPhysBodyId Rebuilt = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);

			/** The server: an impulse in the frame it spawns a body, and a velocity right after it rebuilt the physics state of another. */
			const FNetPhysBodyId ServerWritten = Host.SpawnBody(FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 300.0, 300.0)));
			Host.AddBodyImpulse(ServerWritten, FNetPhysFixture::ServerWorldIndex, FVector(100.0, 0.0, 0.0));
			Host.RecreateBodyPhysicsState(Rebuilt, FNetPhysFixture::ServerWorldIndex);
			Host.SetBodyLinearVelocity(Rebuilt, FNetPhysFixture::ServerWorldIndex, FVector(100.0, 0.0, 0.0));

			/** The owner: an impulse on one body and a velocity on another in the first frame it has them, which the server never does. */
			const FNetPhysBodyId ClientImpulsed = Host.SpawnBody(FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 600.0, 300.0)));
			const FNetPhysBodyId ClientVelocitySet = Host.SpawnBody(FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 900.0, 300.0)));
			int32 FirstSightServerFrame = INDEX_NONE;
			for (int32 FrameIndex = 0; FrameIndex < 60 && FirstSightServerFrame == INDEX_NONE; ++FrameIndex)
			{
				Scene.Tick(1);
				if (Host.DoesBodyExist(ClientImpulsed, OwnerWorld) && Host.DoesBodyExist(ClientVelocitySet, OwnerWorld))
				{
					FirstSightServerFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
					Host.AddBodyImpulse(ClientImpulsed, OwnerWorld, FVector(0.0, 100.0, 0.0));
					Host.SetBodyLinearVelocity(ClientVelocitySet, OwnerWorld, FVector(0.0, 100.0, 0.0));
				}
			}
			if (!Check(TEXT("LIF-09.Scene"), FirstSightServerFrame != INDEX_NONE, TEXT("the owner has the two bodies spawned during play within 60 frames")))
			{
				return;
			}
			Scene.Tick(8);

			/** A write shows as 100 cm/s in the first rows after it, before anything else moves the body. */
			auto FindLargestSpeed = [this](int32 WorldIndex, FNetPhysBodyId Body, int32 FromServerFrame, int32 NumFrames)
			{
				double LargestSpeed = 0.0;
				for (int32 ServerFrame = FromServerFrame; ServerFrame < FromServerFrame + NumFrames; ++ServerFrame)
				{
					FNetPhysStateRow Row;
					if (Fixture.GetRecorder().FindState(WorldIndex, Body.Index, ServerFrame, ENetPhysPass::First, Row))
					{
						LargestSpeed = FMath::Max(LargestSpeed, Row.LinearVelocity.Size());
					}
				}
				return LargestSpeed;
			};
			const double ServerImpulseSpeed = FindLargestSpeed(FNetPhysFixture::ServerWorldIndex, ServerWritten, BaseFrame, 6);
			const double ServerVelocitySpeed = FindLargestSpeed(FNetPhysFixture::ServerWorldIndex, Rebuilt, BaseFrame, 6);
			const double ClientImpulseSpeed = FindLargestSpeed(OwnerWorld, ClientImpulsed, FirstSightServerFrame, 6);
			const double ClientVelocitySpeed = FindLargestSpeed(OwnerWorld, ClientVelocitySet, FirstSightServerFrame, 6);
			LogValue(TEXT("ServerImpulseAtSpawnSpeed"), ServerImpulseSpeed);
			LogValue(TEXT("ServerVelocityAfterRecreateSpeed"), ServerVelocitySpeed);
			LogValue(TEXT("ClientImpulseAtFirstSightSpeed"), ClientImpulseSpeed);
			LogValue(TEXT("ClientVelocityAtFirstSightSpeed"), ClientVelocitySpeed);

			/** Characterization: which of the four writes was applied. None of them logs anything when it is not. */
			const bool bServerImpulseApplied = ServerImpulseSpeed >= 99.0;
			const bool bServerVelocityApplied = ServerVelocitySpeed >= 99.0;
			const bool bClientImpulseApplied = ClientImpulseSpeed >= 99.0;
			const bool bClientVelocityApplied = ClientVelocitySpeed >= 99.0;
			Check(TEXT("LIF-09.1"), bServerImpulseApplied == bPinnedServerImpulseAtSpawnApplied && bServerVelocityApplied == bPinnedServerVelocityAfterRecreateApplied,
				FString::Printf(TEXT("on the server an impulse in the frame of the spawn shows as %.1f cm/s (applied pinned %d) and a velocity set right after a rebuild of the physics state as %.1f cm/s (applied pinned %d)"),
					ServerImpulseSpeed, bPinnedServerImpulseAtSpawnApplied ? 1 : 0, ServerVelocitySpeed, bPinnedServerVelocityAfterRecreateApplied ? 1 : 0));
			Check(TEXT("LIF-09.2"), bClientImpulseApplied == bPinnedClientImpulseAtFirstSightApplied && bClientVelocityApplied == bPinnedClientVelocityAtFirstSightApplied,
				FString::Printf(TEXT("on the owner an impulse in the first frame it has the body shows as %.1f cm/s (applied pinned %d) and a velocity as %.1f cm/s (applied pinned %d)"),
					ClientImpulseSpeed, bPinnedClientImpulseAtFirstSightApplied ? 1 : 0, ClientVelocitySpeed, bPinnedClientVelocityAtFirstSightApplied ? 1 : 0));

			RecorderHash.Add((bServerImpulseApplied ? 1 : 0) + (bServerVelocityApplied ? 2 : 0) + (bClientImpulseApplied ? 4 : 0) + (bClientVelocityApplied ? 8 : 0));
			/** The first states of a body whose physics starts while it moves are applied by the measured ping, which no run repeats: its client rows stay out of the hash. */
			const int32 BodiesWrittenEarly[] = { Rebuilt.Index, ServerWritten.Index, ClientImpulsed.Index, ClientVelocitySet.Index };
			Recorder.AddRowsToHash(RecorderHash, BaseFrame, BodiesWrittenEarly);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-10 A live Resimulation body made non-dynamic and non-collidable, then dynamic again"), [this, Context]()
		{
			FNetPhysSafeScene Scene(Fixture);
			TArray<FNetPhysBodyId> Bodies;
			/** A body that hangs at 600 cm until the script drops it on every machine. */
			FNetPhysBodyParams BodyParams;
			BodyParams.Location = FVector(0.0, 0.0, 600.0);
			BodyParams.bEnableGravity = false;
			if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&BodyParams, 1), Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
			{
				return;
			}
			const FNetPhysBodyId Body = Bodies[0];
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 DropFrame = Scene.PickFutureServerFrame(8);
			FNetPhysScriptedForce Drop;
			Drop.BodyIndex = Body.Index;
			Drop.Acceleration = FVector(0.0, 0.0, -980.0);
			Drop.StartServerFrame = DropFrame;
			Fixture.GetRecorder().AddScriptedForce(Drop);

			/** Ten frames into the fall every machine turns the simulation and the collision of the body off on the tick of the same server frame; a second later it turns them on again. */
			const int32 FreezeFrame = DropFrame + 10;
			const int32 ThawFrame = FreezeFrame + 90;
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Scene.At(WorldIndex, FreezeFrame, [this, Body, WorldIndex]()
				{
					Fixture.GetHost().SetBodySimulatePhysics(Body, WorldIndex, false);
					Fixture.GetHost().SetBodyCollisionEnabled(Body, WorldIndex, false);
				});
				Scene.At(WorldIndex, ThawFrame, [this, Body, WorldIndex]()
				{
					Fixture.GetHost().SetBodyCollisionEnabled(Body, WorldIndex, true);
					Fixture.GetHost().SetBodySimulatePhysics(Body, WorldIndex, true);
				});
			}
			Scene.TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, FreezeFrame + 20);
			const int32 NumResimsWhenFrozen = CountClientResims();
			Scene.TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, FreezeFrame + 80);

			FNetPhysRenderedPose ServerPose;
			const bool bHasServerPose = Host.GetRenderedPose(Body, FNetPhysFixture::ServerWorldIndex, ServerPose);
			const double OwnerShownDistanceCm = MeasureShownDistanceCm(OwnerClient, Body);
			const double ObserverShownDistanceCm = MeasureShownDistanceCm(ObserverClient, Body);
			LogValue(TEXT("FrozenHeight"), ServerPose.Position.Z);
			LogValue(TEXT("OwnerFrozenDistanceCm"), OwnerShownDistanceCm);
			LogValue(TEXT("ObserverFrozenDistanceCm"), ObserverShownDistanceCm);
			Check(TEXT("LIF-10.1"), bHasServerPose && ServerPose.Position.Z > 400.0 && ServerPose.Position.Z < 600.0 && OwnerShownDistanceCm >= 0.0 && OwnerShownDistanceCm <= 1.0 && ObserverShownDistanceCm >= 0.0 && ObserverShownDistanceCm <= 1.0,
				FString::Printf(TEXT("the body is frozen in its fall at z %.1f on the server; the owner shows it %.3f cm and the observer %.3f cm from there (the same place expected, within the 1 cm the replicated location is rounded to)"),
					ServerPose.Position.Z, OwnerShownDistanceCm, ObserverShownDistanceCm));

			const int32 NumResimsWhileFrozen = CountClientResims() - NumResimsWhenFrozen;
			FNetPhysBodyStatus OwnerStatus;
			const bool bHasStatus = Host.GetStatus(Body, OwnerClient, OwnerStatus);
			LogValue(TEXT("ClientResimsWhileFrozen"), NumResimsWhileFrozen);
			Check(TEXT("LIF-10.2"), NumResimsWhileFrozen == 0 && bHasStatus && OwnerStatus.RequestedMode == EPhysicsReplicationMode::Resimulation,
				FString::Printf(TEXT("frozen, the clients resimulated %d times in two seconds (none expected: no loop) and the owner's copy still asks for Resimulation (mode %d)"), NumResimsWhileFrozen, static_cast<int32>(OwnerStatus.RequestedMode)));

			Scene.TickUntilUpcoming(FNetPhysFixture::ServerWorldIndex, ThawFrame + 90);
			const int32 NumResimsBeforeSettled = CountClientResims();
			Scene.TickServerSteps(60);
			FNetPhysStateRow ServerRow;
			const bool bLanded = GetLatestRow(FNetPhysFixture::ServerWorldIndex, Body, ServerRow) && ServerRow.Position.Z < 60.0;
			int32 NumOwnerFrames = 0;
			int32 NumObserverFrames = 0;
			const double OwnerErrorCm = MeasureSettledErrorCm(OwnerClient, Body, 20, NumOwnerFrames);
			const double ObserverErrorCm = MeasureSettledErrorCm(ObserverClient, Body, 20, NumObserverFrames);
			const int32 NumResimsSettled = CountClientResims() - NumResimsBeforeSettled;
			const bool bHasStatusAfter = Host.GetStatus(Body, OwnerClient, OwnerStatus);
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			LogValue(TEXT("ClientResimsInLastTwoSeconds"), NumResimsSettled);
			Check(TEXT("LIF-10.3"), bLanded && NumOwnerFrames > 0 && NumObserverFrames > 0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm && NumResimsSettled == 0
				&& bHasStatusAfter && OwnerStatus.EffectiveMode == EPhysicsReplicationMode::Resimulation,
				FString::Printf(TEXT("dynamic again, the body landed on the server (z %.1f); the owner has it at most %.3f cm and the observer %.3f cm from it (tolerance %.1f cm), the clients resimulated %d times in the last two seconds (none expected) and the owner's effective mode is %d (Resimulation expected)"),
					ServerRow.Position.Z, OwnerErrorCm, ObserverErrorCm, ToleranceCm, NumResimsSettled, static_cast<int32>(OwnerStatus.EffectiveMode)));

			/** The first states of a body whose physics starts while it moves are applied by the measured ping, which no run repeats: its client rows stay out of the hash. */
			Recorder.AddRowsToHash(RecorderHash, DropFrame, MakeArrayView(&Body.Index, 1));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-03 Pooled body enabled and disabled at a high rate, reused"), [this, Context]()
		{
			RunPooledBody(Context, TEXT("LIF-03"), /*bMovedWhenPooled*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-03b Pooled body moved and put into use in the same server frame"), [this, Context]()
		{
			RunPooledBody(Context, TEXT("LIF-03b"), /*bMovedWhenPooled*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LIF-11 A pawn enters and leaves a vehicle"), [this, Context]()
		{
			if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			Host.SpawnFloor(0.0f);
			const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
			/** The vehicle: a second pawn nobody possesses yet, 3 m along Y, replicated in Default mode on every machine. */
			FNetPhysPawnParams VehicleParams;
			VehicleParams.Location = FVector(0.0, 300.0, Host.GetBodyHalfHeight() + 1.0);
			VehicleParams.OwnerClient = INDEX_NONE;
			const FNetPhysBodyId Vehicle = Host.SpawnPawn(VehicleParams);
			if (!Check(TEXT("LIF-11.Vehicle"), Vehicle.IsValid(), TEXT("the host builds a pawn nobody possesses")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
			{
				return;
			}
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Host.SetBodyMode(Vehicle, WorldIndex, EPhysicsReplicationMode::Default);
			}
			const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			Fixture.TickFrames(30);

			/** Enter: the pawn stops simulating on every machine, is attached to the vehicle, and its player possesses the vehicle. */
			const int32 EnterFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Host.SetBodySimulatePhysics(Pawn, WorldIndex, false);
			}
			Host.AttachBody(Pawn, Vehicle, /*bWeld*/ false);
			Host.PossessPawn(Vehicle, OwnerClient);
			const bool bDrivesVehicle = Fixture.TickUntil([this, Vehicle]() { return Fixture.GetHost().IsPawnControlledByOwner(Vehicle); }, 120);
			if (!Check(TEXT("LIF-11.Scene"), bControlled && bDrivesVehicle, FString::Printf(TEXT("the owner controlled the pawn (%d) and, after entering, controls the vehicle (%d)"), bControlled ? 1 : 0, bDrivesVehicle ? 1 : 0)))
			{
				return;
			}
			Fixture.TickFrames(20);
			const int32 RideFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			const int32 NumOwnerResimsBeforeRide = Recorder.NumResims(OwnerWorld);
			Host.SetPawnMoveInput(Vehicle, FVector2D(0.5, 0.0));
			Fixture.TickFrames(30);
			Host.SetPawnMoveInput(Vehicle, FVector2D::ZeroVector);
			Fixture.TickPhysicsFrames(90);
			const int32 LeaveFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
			const int32 NumOwnerResimsInRide = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBeforeRide;

			/** The pawn's flow stops: its owner builds no input for it while it rides. */
			const TArray<FNetPhysPawnCallbackRow> OwnerPawnRowsInRide = Host.GetPawnCallbackRows(Pawn, OwnerWorld);
			int32 NumPawnInputsBuiltInRide = 0;
			for (int32 RowIndex = 0; RowIndex < OwnerPawnRowsInRide.Num(); ++RowIndex)
			{
				const FNetPhysPawnCallbackRow& Row = OwnerPawnRowsInRide[RowIndex];
				NumPawnInputsBuiltInRide += (Row.Kind == ENetPhysPawnCallback::BuildInput && !Row.bIsResim && Row.ServerFrame >= RideFrame && Row.ServerFrame < LeaveFrame) ? 1 : 0;
			}
			FNetPhysRenderedPose ServerVehiclePose;
			FNetPhysRenderedPose ServerPawnPose;
			const bool bHasPoses = Host.GetRenderedPose(Vehicle, FNetPhysFixture::ServerWorldIndex, ServerVehiclePose) && Host.GetRenderedPose(Pawn, FNetPhysFixture::ServerWorldIndex, ServerPawnPose);
			const double RiderOffsetCm = FVector::Dist(ServerPawnPose.Position - ServerVehiclePose.Position, FVector(0.0, -300.0, 0.0));
			LogValue(TEXT("PawnInputsBuiltInRide"), NumPawnInputsBuiltInRide);
			LogValue(TEXT("VehicleTravelCm"), ServerVehiclePose.Position.X);
			LogValue(TEXT("RiderOffsetCm"), RiderOffsetCm);
			Check(TEXT("LIF-11.1"), NumPawnInputsBuiltInRide == 0 && bHasPoses && ServerVehiclePose.Position.X > 50.0 && RiderOffsetCm <= 5.0,
				FString::Printf(TEXT("riding, the owner built %d inputs for the pawn (none expected: its flow stops); on the server the vehicle went %.1f cm along X and the pawn is %.3f cm from its seat (at most 5 cm expected)"),
					NumPawnInputsBuiltInRide, ServerVehiclePose.Position.X, RiderOffsetCm));

			const double OwnerVehicleDistanceCm = MeasureShownDistanceCm(OwnerClient, Vehicle);
			LogValue(TEXT("OwnerResimsInRide"), NumOwnerResimsInRide);
			LogValue(TEXT("OwnerVehicleDistanceCm"), OwnerVehicleDistanceCm);
			Check(TEXT("LIF-11.2"), NumOwnerResimsInRide == 0 && OwnerVehicleDistanceCm >= 0.0 && OwnerVehicleDistanceCm <= ToleranceCm,
				FString::Printf(TEXT("the vehicle's owner is not corrected: the owner resimulated %d times during the ride (none expected) and at rest shows the vehicle %.3f cm from where the server shows it; tolerance %.1f cm"), NumOwnerResimsInRide, OwnerVehicleDistanceCm, ToleranceCm));

			/** Leave: the player possesses the pawn again, the pawn is detached and simulates again on every machine, and is driven for a second. */
			Host.PossessPawn(Pawn, OwnerClient);
			Host.DetachBody(Pawn);
			for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
			{
				Host.SetBodySimulatePhysics(Pawn, WorldIndex, true);
			}
			const bool bControlsPawnAgain = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			Fixture.TickFrames(20);
			Host.SetPawnMoveInput(Pawn, FVector2D(-0.5, 0.0));
			Fixture.TickFrames(30);
			const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
			const int32 FromFrame = ToFrame - 14;
			Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
			Fixture.TickPhysicsFrames(120);

			const FNetPhysInputComparison Comparison = CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex), Host.GetPawnCallbackRows(Pawn, OwnerWorld), FromFrame, ToFrame);
			int32 NumPawnFrames = 0;
			const double PawnErrorCm = MeasureSettledErrorCm(ObserverClient, Pawn, 20, NumPawnFrames);
			LogValue(TEXT("PawnInputsAppliedAfterLeaving"), Comparison.NumEqual);
			LogValue(TEXT("ObserverPawnErrorCm"), PawnErrorCm);
			Check(TEXT("LIF-11.3"), bControlsPawnAgain && Comparison.NumServerFrames == 15 && Comparison.NumEqual == 15 && NumPawnFrames > 0 && PawnErrorCm <= ToleranceCm,
				FString::Printf(TEXT("the pawn's flow resumes: the owner controls it again (%d), over server frames %d to %d the server applied an input on %d frames, %d of them the owner's for that frame (15 each expected), and at rest the observer has the pawn at most %.3f cm from the server's; tolerance %.1f cm"),
					bControlsPawnAgain ? 1 : 0, FromFrame, ToFrame, Comparison.NumServerFrames, Comparison.NumEqual, PawnErrorCm, ToleranceCm));

			RecorderHash.Add(NumPawnInputsBuiltInRide);
			RecorderHash.Add(Comparison.NumEqual);
			RecorderHash.Add(EnterFrame - RideFrame);
		}, ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn | ENetPhysHostCapability::ModePerBody);
	});
}

bool FNetPhysFlowLifeSpec::GetLatestRow(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, UE::NetPhysics::Tests::FNetPhysStateRow& OutRow) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(WorldIndex, Body.Index);
	return LatestServerFrame != INDEX_NONE && Recorder.FindState(WorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, OutRow);
}

double FNetPhysFlowLifeSpec::MeasureSettledErrorCm(int32 ClientIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames, int32& OutNumFrames) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	return Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(ClientIndex), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - NumFrames + 1, LatestServerFrame, ENetPhysPass::Last, OutNumFrames);
}

double FNetPhysFlowLifeSpec::MeasureShownDistanceCm(int32 ClientIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysRenderedPose ServerPose;
	FNetPhysRenderedPose ClientPose;
	IHost& Host = Fixture.GetHost();
	if (!Host.GetRenderedPose(Body, FNetPhysFixture::ServerWorldIndex, ServerPose) || !Host.GetRenderedPose(Body, FNetPhysFixture::GetClientWorldIndex(ClientIndex), ClientPose))
	{
		return -1.0;
	}
	return FVector::Dist(ServerPose.Position, ClientPose.Position);
}

int32 FNetPhysFlowLifeSpec::CountClientResims() const
{
	int32 NumResims = 0;
	for (int32 WorldIndex = 1; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumResims += Fixture.GetRecorder().NumResims(WorldIndex);
	}
	return NumResims;
}

int32 FNetPhysFlowLifeSpec::TickUntilExistence(UE::NetPhysics::Tests::FNetPhysBodyId Body, bool bExists, int32 MaxFrames)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	for (int32 FrameIndex = 0; FrameIndex <= MaxFrames; ++FrameIndex)
	{
		bool bAllAsAsked = true;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			bAllAsAsked &= Host.DoesBodyExist(Body, WorldIndex) == bExists;
		}
		if (bAllAsAsked)
		{
			return FrameIndex;
		}
		Fixture.TickFrames(1);
	}
	return INDEX_NONE;
}

void FNetPhysFlowLifeSpec::SetPooledBodyInUse(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex, bool bInUse)
{
	UE::NetPhysics::Tests::IHost& Host = Fixture.GetHost();
	if (bInUse)
	{
		Host.SetBodyCollisionEnabled(Body, WorldIndex, true);
		Host.SetBodySimulatePhysics(Body, WorldIndex, true);
	}
	else
	{
		Host.SetBodySimulatePhysics(Body, WorldIndex, false);
		Host.SetBodyCollisionEnabled(Body, WorldIndex, false);
	}
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowLifeSpec::MakeRestingBodyParams(double X, double Y) const
{
	UE::NetPhysics::Tests::FNetPhysBodyParams Params;
	Params.Location = FVector(X, Y, 51.0);
	return Params;
}

void FNetPhysFlowLifeSpec::RunLateJoiner(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, ENetPhysPawnModel Model)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Host.SpawnFloor(0.0f);
	FNetPhysPawnParams PawnParams;
	PawnParams.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	PawnParams.OwnerClient = OwnerClient;
	PawnParams.Model = Model;
	const FNetPhysBodyId Pawn = Host.SpawnPawn(PawnParams);
	FNetPhysBodyParams DriftingParams = FNetPhysSafeScene::MakeFloatingBodyParams(FVector(0.0, 500.0, 300.0));
	DriftingParams.LinearVelocity = FVector(100.0, 0.0, 0.0);
	const FNetPhysBodyId Drifting = Host.SpawnBody(DriftingParams);
	if (!Check(*FString::Printf(TEXT("%s.Pawn"), Id), Pawn.IsValid(), TEXT("the host builds the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	Host.SetPawnMoveInput(Pawn, FVector2D(0.5, 0.0));
	Fixture.TickFrames(20);

	/** A third client joins while the pawn is driven and the body drifts. */
	const int32 JoinerClient = Fixture.AddClient();
	if (JoinerClient == INDEX_NONE || !bControlled)
	{
		return;
	}
	const int32 JoinerWorld = FNetPhysFixture::GetClientWorldIndex(JoinerClient);
	const bool bSynced = Fixture.TickUntilSynced();
	const int32 NumFramesUntilPawn = TickUntilExistence(Pawn, /*bExists*/ true, 120);
	const int32 NumFramesUntilDrifting = TickUntilExistence(Drifting, /*bExists*/ true, 120);
	Fixture.TickFrames(30);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(150);

	const FNetPhysPawnStatus JoinerStatus = Host.GetPawnStatus(Pawn, JoinerWorld);
	LogValue(TEXT("JoinerInputHistorySize"), JoinerStatus.InputHistorySize);
	LogValue(TEXT("JoinerCallbackRows"), JoinerStatus.NumCallbackRows);
	Check(*FString::Printf(TEXT("%s.1"), Id), bSynced && NumFramesUntilPawn != INDEX_NONE && NumFramesUntilDrifting != INDEX_NONE && JoinerStatus.bExists && JoinerStatus.bHasComponent && JoinerStatus.bHasPhysicsThreadHalf
		&& JoinerStatus.bHasInputHistory && JoinerStatus.bHasStateHistory && JoinerStatus.InputHistorySize > 0 && !JoinerStatus.bIsLocallyControlled && JoinerStatus.LocalRole == ROLE_SimulatedProxy,
		FString::Printf(TEXT("the joiner has the pawn and the body, and the pawn's network physics component there has its physics thread half (%d), an input history (%d, %d frames) and a state history (%d), as a simulated proxy (role %d, locally controlled %d)"),
			JoinerStatus.bHasPhysicsThreadHalf ? 1 : 0, JoinerStatus.bHasInputHistory ? 1 : 0, JoinerStatus.InputHistorySize, JoinerStatus.bHasStateHistory ? 1 : 0, static_cast<int32>(JoinerStatus.LocalRole), JoinerStatus.bIsLocallyControlled ? 1 : 0));

	/** What the model's transport delivered to the joiner: the legacy proxies with their delta sources, or the collections of the payload model. */
	const bool bStatesArrived = Model == ENetPhysPawnModel::Payload ? JoinerStatus.NumStateCollectionElements > 0 : JoinerStatus.bHoldsLegacyStates;
	const bool bRemoteInputsArrived = Model == ENetPhysPawnModel::Payload ? JoinerStatus.NumRemoteInputCollectionElements > 0 : JoinerStatus.bHoldsLegacyRemoteInputs;
	Check(*FString::Printf(TEXT("%s.2"), Id), bStatesArrived && bRemoteInputsArrived && JoinerStatus.NumCallbackRows > 0,
		FString::Printf(TEXT("the joiner received the pawn's states (%d) and remote inputs (%d) through the model's transport and its drive was called %d times"), bStatesArrived ? 1 : 0, bRemoteInputsArrived ? 1 : 0, JoinerStatus.NumCallbackRows));

	int32 NumPawnFrames = 0;
	int32 NumDriftingFrames = 0;
	const double PawnErrorCm = MeasureSettledErrorCm(JoinerClient, Pawn, 20, NumPawnFrames);
	const double DriftingErrorCm = MeasureSettledErrorCm(JoinerClient, Drifting, 20, NumDriftingFrames);
	LogValue(TEXT("JoinerPawnErrorCm"), PawnErrorCm);
	LogValue(TEXT("JoinerDriftingErrorCm"), DriftingErrorCm);
	FNetPhysStateRow ServerPawnRow;
	const bool bPawnTravelled = GetLatestRow(FNetPhysFixture::ServerWorldIndex, Pawn, ServerPawnRow) && ServerPawnRow.Position.X > 50.0;
	LogValue(TEXT("PawnTravelCm"), ServerPawnRow.Position.X);
	Check(*FString::Printf(TEXT("%s.3"), Id), bPawnTravelled && NumPawnFrames > 0 && NumDriftingFrames > 0 && PawnErrorCm <= ToleranceCm && DriftingErrorCm <= ToleranceCm,
		FString::Printf(TEXT("five seconds after the join the pawn has travelled %.1f cm on the server and the joiner has it at most %.3f cm and the drifting body %.3f cm from the server's; tolerance %.1f cm"), ServerPawnRow.Position.X, PawnErrorCm, DriftingErrorCm, ToleranceCm));

	RecorderHash.Add(JoinerStatus.InputHistorySize);
	Recorder.AddRowsToHash(RecorderHash, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index), MakeArrayView(&Pawn.Index, 1));
}

void FNetPhysFlowLifeSpec::RunPickUp(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bWeld, EPickUpChecks Checks)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	/** The item rests on the floor right beside the pawn. */
	const FNetPhysBodyId Item = Host.SpawnBody(MakeRestingBodyParams(0.0, 101.0));
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return;
	}
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	Fixture.TickFrames(30);
	if (!Check(*FString::Printf(TEXT("%s.Scene"), Id), bControlled, TEXT("the owner controls the pawn locally within 120 frames")))
	{
		return;
	}

	/** Pick up: an item that is attached stops simulating on every machine first, as game code makes it; a welded one goes on simulating as part of the pawn's body. */
	if (!bWeld)
	{
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Host.SetBodySimulatePhysics(Item, WorldIndex, false);
		}
	}
	Host.AttachBody(Item, Pawn, bWeld);
	Fixture.TickFrames(20);
	Host.SetPawnMoveInput(Pawn, FVector2D(0.5, 0.0));
	Fixture.TickFrames(30);
	Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsBeforeCarriedRest = CountClientResims();
	Fixture.TickPhysicsFrames(30);

	FNetPhysRenderedPose ServerPawnPose;
	FNetPhysRenderedPose ServerItemPose;
	const bool bHasPoses = Host.GetRenderedPose(Pawn, FNetPhysFixture::ServerWorldIndex, ServerPawnPose) && Host.GetRenderedPose(Item, FNetPhysFixture::ServerWorldIndex, ServerItemPose);
	const double CarriedOffsetCm = FVector::Dist(ServerItemPose.Position - ServerPawnPose.Position, FVector(0.0, 101.0, 0.0));
	const double OwnerItemDistanceCm = MeasureShownDistanceCm(OwnerClient, Item);
	const double ObserverItemDistanceCm = MeasureShownDistanceCm(ObserverClient, Item);
	const int32 NumResimsCarriedAtRest = CountClientResims() - NumResimsBeforeCarriedRest;
	LogValue(TEXT("PawnTravelCm"), ServerPawnPose.Position.X);
	LogValue(TEXT("CarriedOffsetCm"), CarriedOffsetCm);
	LogValue(TEXT("OwnerCarriedItemDistanceCm"), OwnerItemDistanceCm);
	LogValue(TEXT("ObserverCarriedItemDistanceCm"), ObserverItemDistanceCm);
	LogValue(TEXT("ClientResimsCarriedAtRest"), NumResimsCarriedAtRest);
	Check(*FString::Printf(TEXT("%s.1"), Id), bHasPoses && ServerPawnPose.Position.X > 50.0 && CarriedOffsetCm <= 5.0,
		FString::Printf(TEXT("on the server the pawn carried the item %.1f cm along X and the item is %.3f cm from its place beside the pawn (at most 5 cm expected)"), ServerPawnPose.Position.X, CarriedOffsetCm));
	FNetPhysRenderedPose OwnerPawnPose;
	FNetPhysRenderedPose OwnerItemPose;
	const bool bHasOwnerPoses = Host.GetRenderedPose(Pawn, OwnerWorld, OwnerPawnPose) && Host.GetRenderedPose(Item, OwnerWorld, OwnerItemPose);
	const FVector OwnerItemOffset = OwnerItemPose.Position - OwnerPawnPose.Position;
	LogValue(TEXT("OwnerItemOffsetFromPawnX"), OwnerItemOffset.X);
	LogValue(TEXT("OwnerItemOffsetFromPawnY"), OwnerItemOffset.Y);
	if (Checks != EPickUpChecks::WithoutClientsWhileCarried)
	{
		Check(*FString::Printf(TEXT("%s.2"), Id), bHasOwnerPoses && OwnerItemDistanceCm >= 0.0 && OwnerItemDistanceCm <= ToleranceCm && ObserverItemDistanceCm >= 0.0 && ObserverItemDistanceCm <= ToleranceCm && NumResimsCarriedAtRest == 0,
			FString::Printf(TEXT("carried and at rest, the owner shows the item %.3f cm and the observer %.3f cm from where the server shows it (tolerance %.1f cm; on the owner it is %s cm from the pawn, 101 along Y on the server) and the clients resimulated %d times in the last second (none expected)"),
				OwnerItemDistanceCm, ObserverItemDistanceCm, ToleranceCm, *OwnerItemOffset.ToCompactString(), NumResimsCarriedAtRest));
	}
	if (Checks == EPickUpChecks::ClientsWhileCarriedOnly)
	{
		Recorder.AddRowsToHash(RecorderHash, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index), MakeArrayView(&Item.Index, 1));
		return;
	}

	/** Drop: detached, and simulating again on every machine. */
	Host.DetachBody(Item);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.SetBodySimulatePhysics(Item, WorldIndex, true);
	}
	Fixture.TickPhysicsFrames(90);
	const int32 NumResimsBeforeDroppedRest = CountClientResims();
	Fixture.TickPhysicsFrames(60);

	FNetPhysBodyStatus OwnerStatus;
	const bool bHasStatus = Host.GetStatus(Item, OwnerClient, OwnerStatus);
	FNetPhysStateRow OwnerItemRow;
	const bool bOwnerSimulatesItem = GetLatestRow(OwnerWorld, Item, OwnerItemRow) && !OwnerItemRow.bKinematic;
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	int32 NumPawnFrames = 0;
	const double OwnerErrorCm = MeasureSettledErrorCm(OwnerClient, Item, 20, NumOwnerFrames);
	const double ObserverErrorCm = MeasureSettledErrorCm(ObserverClient, Item, 20, NumObserverFrames);
	const double PawnErrorCm = MeasureSettledErrorCm(ObserverClient, Pawn, 20, NumPawnFrames);
	const int32 NumResimsDroppedAtRest = CountClientResims() - NumResimsBeforeDroppedRest;
	LogValue(TEXT("OwnerDroppedItemErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverDroppedItemErrorCm"), ObserverErrorCm);
	LogValue(TEXT("ClientResimsDroppedAtRest"), NumResimsDroppedAtRest);
	Check(*FString::Printf(TEXT("%s.3"), Id), bHasStatus && OwnerStatus.bHasReplicationTarget && OwnerStatus.EffectiveMode == EPhysicsReplicationMode::Resimulation && OwnerStatus.LastResult == EPhysicsReplicationTargetResult::Applied && bOwnerSimulatesItem,
		FString::Printf(TEXT("dropped, the item is back in the flow on the owner: it simulates (%d), has a target (%d) in Resimulation (mode %d) with last result Applied (%d)"),
			bOwnerSimulatesItem ? 1 : 0, OwnerStatus.bHasReplicationTarget ? 1 : 0, static_cast<int32>(OwnerStatus.EffectiveMode), static_cast<int32>(OwnerStatus.LastResult)));
	Check(*FString::Printf(TEXT("%s.4"), Id), NumOwnerFrames > 0 && NumObserverFrames > 0 && NumPawnFrames > 0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm && PawnErrorCm <= ToleranceCm && NumResimsDroppedAtRest == 0,
		FString::Printf(TEXT("dropped and at rest, the owner has the item at most %.3f cm and the observer %.3f cm from the server's, the observer the pawn %.3f cm (tolerance %.1f cm), and the clients resimulated %d times in the last two seconds (none expected)"),
			OwnerErrorCm, ObserverErrorCm, PawnErrorCm, ToleranceCm, NumResimsDroppedAtRest));

	/** The first states of a body whose physics starts while it moves are applied by the measured ping, which no run repeats: its client rows stay out of the hash. */
	Recorder.AddRowsToHash(RecorderHash, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index), MakeArrayView(&Item.Index, 1));
}

void FNetPhysFlowLifeSpec::RunPooledBody(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bMovedWhenPooled)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysSafeScene Scene(Fixture);
	TArray<FNetPhysBodyId> Bodies;
	/** Two places on the floor, 10 m apart, that the uses alternate between; the body starts in use at the second. */
	const FVector Places[2] = { FVector(0.0, 0.0, 50.0), FVector(1000.0, 0.0, 50.0) };
	FNetPhysBodyParams PooledParams;
	PooledParams.Location = Places[1];
	if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&PooledParams, 1), Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
	{
		return;
	}
	const FNetPhysBodyId Pooled = Bodies[0];
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Host.StartCountingBodyEvents(Pooled, WorldIndex);
	}
	Scene.Tick(5);

	/** Eight uses of six frames with six frames in the pool between them; the clients follow the server four frames later, as they would a replicated flag. */
	constexpr int32 NumUses = 8;
	const FVector LastPlace = Places[(NumUses - 1) % 2];
	int32 NumServerHitsBeforeLastUse = 0;
	int32 NumOwnerHitsBeforeLastUse = 0;
	int32 NumServerHitsInFirstFramesOfLastUse = 0;
	for (int32 UseIndex = 0; UseIndex < NumUses; ++UseIndex)
	{
		SetPooledBodyInUse(Pooled, FNetPhysFixture::ServerWorldIndex, false);
		if (bMovedWhenPooled)
		{
			Host.TeleportBody(Pooled, Places[UseIndex % 2], FQuat::Identity, ENetPhysTeleport::ResetPhysics);
		}
		Scene.Tick(4);
		for (int32 WorldIndex = 1; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			SetPooledBodyInUse(Pooled, WorldIndex, false);
		}
		Scene.Tick(2);
		NumServerHitsBeforeLastUse = Host.GetBodyEventCounts(Pooled, FNetPhysFixture::ServerWorldIndex).NumHits;
		if (!bMovedWhenPooled)
		{
			Host.TeleportBody(Pooled, Places[UseIndex % 2], FQuat::Identity, ENetPhysTeleport::ResetPhysics);
		}
		SetPooledBodyInUse(Pooled, FNetPhysFixture::ServerWorldIndex, true);
		Scene.Tick(3);
		NumServerHitsInFirstFramesOfLastUse = Host.GetBodyEventCounts(Pooled, FNetPhysFixture::ServerWorldIndex).NumHits - NumServerHitsBeforeLastUse;
		Scene.Tick(1);
		NumOwnerHitsBeforeLastUse = Host.GetBodyEventCounts(Pooled, OwnerWorld).NumHits;
		for (int32 WorldIndex = 1; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			SetPooledBodyInUse(Pooled, WorldIndex, true);
		}
		if (UseIndex + 1 < NumUses)
		{
			Scene.Tick(2);
		}
	}

	/** The last use: where the owner's body is on its first frame, and how long until it is at the place of the use. */
	const int32 OwnerUseEngineFrame = Fixture.GetEngineFrame();
	double StartDistanceCm = -1.0;
	double DistanceCm = -1.0;
	int32 NumFramesUntilAtPlace = INDEX_NONE;
	auto ReadOwnerDistance = [this, Pooled, OwnerWorld, LastPlace, OwnerUseEngineFrame](double& OutDistanceCm, int32& InOutNumFramesUntilAtPlace)
	{
		FNetPhysStateRow OwnerRow;
		OutDistanceCm = GetLatestRow(OwnerWorld, Pooled, OwnerRow) ? FVector::Dist(OwnerRow.Position, LastPlace) : -1.0;
		if (InOutNumFramesUntilAtPlace == INDEX_NONE && OutDistanceCm >= 0.0 && OutDistanceCm <= 20.0)
		{
			InOutNumFramesUntilAtPlace = Fixture.GetEngineFrame() - OwnerUseEngineFrame;
		}
	};
	Scene.Tick(1);
	ReadOwnerDistance(StartDistanceCm, NumFramesUntilAtPlace);
	FNetPhysStateRow ObserverStartRow;
	const double ObserverStartDistanceCm = GetLatestRow(FNetPhysFixture::GetClientWorldIndex(ObserverClient), Pooled, ObserverStartRow) ? FVector::Dist(ObserverStartRow.Position, LastPlace) : -1.0;
	Scene.Tick(2);
	ReadOwnerDistance(DistanceCm, NumFramesUntilAtPlace);

	/** The body is put into use touching the floor, so it is in contact from its first step. */
	const int32 NumServerHitsInLastUse = Host.GetBodyEventCounts(Pooled, FNetPhysFixture::ServerWorldIndex).NumHits - NumServerHitsBeforeLastUse;
	const int32 NumOwnerHitsInLastUse = Host.GetBodyEventCounts(Pooled, OwnerWorld).NumHits - NumOwnerHitsBeforeLastUse;
	LogValue(TEXT("ServerHitsInLastUse"), NumServerHitsInLastUse);
	LogValue(TEXT("OwnerHitsInLastUse"), NumOwnerHitsInLastUse);
	Check(*FString::Printf(TEXT("%s.1"), Id), NumServerHitsInLastUse >= 1 && NumOwnerHitsInLastUse >= 1,
		FString::Printf(TEXT("a hit in the first frames of a use is kept: the server's game thread got %d hit events in the 7 frames since the last use began and the owner's %d in the 3 frames since its own began (at least one each expected)"), NumServerHitsInLastUse, NumOwnerHitsInLastUse));

	/** A resimulation on the owner back into the time the body was in the pool and its previous use. */
	const double DistanceBeforeResimCm = DistanceCm;
	FNetPhysResimRow Resim;
	const bool bResimRan = Scene.RunRequestedResim(Pooled, OwnerClient, 6, Resim);
	double LargestDistanceAfterResimCm = 0.0;
	for (int32 FrameIndex = 0; FrameIndex < 30; ++FrameIndex)
	{
		ReadOwnerDistance(DistanceCm, NumFramesUntilAtPlace);
		LargestDistanceAfterResimCm = FMath::Max(LargestDistanceAfterResimCm, DistanceCm);
		Scene.Tick(1);
	}
	LogValue(TEXT("OwnerStartDistanceCm"), StartDistanceCm);
	LogValue(TEXT("OwnerDistanceBeforeResimCm"), DistanceBeforeResimCm);
	LogValue(TEXT("OwnerLargestDistanceAfterResimCm"), LargestDistanceAfterResimCm);
	LogValue(TEXT("OwnerFramesUntilAtPlace"), NumFramesUntilAtPlace);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	if (bMovedWhenPooled)
	{
		Check(*FString::Printf(TEXT("%s.2"), Id), bResimRan && StartDistanceCm >= 0.0 && StartDistanceCm <= 20.0 && DistanceBeforeResimCm <= 20.0 && LargestDistanceAfterResimCm <= 20.0,
			FString::Printf(TEXT("nothing of the earlier uses leaks into this one: the owner's body starts the use %.2f cm from its place, is %.2f cm from it before a resimulation of %d steps across the start of the use and at most %.2f cm in the second after (20 cm allowed; the previous use was 1000 cm away)"),
				StartDistanceCm, DistanceBeforeResimCm, Resim.NumSteps, LargestDistanceAfterResimCm));
	}
	else
	{
		LogValue(TEXT("ObserverStartDistanceCm"), ObserverStartDistanceCm);
		LogValue(TEXT("ServerHitsInFirstFramesOfLastUse"), NumServerHitsInFirstFramesOfLastUse);
		Check(*FString::Printf(TEXT("%s.2"), Id), bResimRan && StartDistanceCm >= 0.0 && StartDistanceCm <= 20.0 && ObserverStartDistanceCm >= 0.0 && ObserverStartDistanceCm <= 20.0 && DistanceBeforeResimCm <= 20.0 && LargestDistanceAfterResimCm <= 20.0,
			FString::Printf(TEXT("a body the server moved in the frame it put it into use starts the use at its new place on the clients and stays there: the owner's starts %.2f cm from it and the observer's %.2f cm, the owner's is %.2f cm from it before a resimulation of %d steps across the start of the use and at most %.2f cm in the second after, and within 20 cm %d frames into the use (20 cm allowed; the previous use was 1000 cm away)"),
				StartDistanceCm, ObserverStartDistanceCm, DistanceBeforeResimCm, Resim.NumSteps, LargestDistanceAfterResimCm, NumFramesUntilAtPlace));
		Check(*FString::Printf(TEXT("%s.4"), Id), NumOwnerHitsInLastUse <= NumServerHitsInFirstFramesOfLastUse,
			FString::Printf(TEXT("a hit in the first frames of a use is kept, not multiplied: the owner's game thread got %d hit events in the first 3 frames of its use, the server's %d in the first 3 of its own (no more than the server expected)"), NumOwnerHitsInLastUse, NumServerHitsInFirstFramesOfLastUse));
	}

	Scene.TickServerSteps(60);
	const int32 NumResimsBeforeSettled = CountClientResims();
	Scene.TickServerSteps(60);
	int32 NumOwnerFrames = 0;
	int32 NumObserverFrames = 0;
	const double OwnerErrorCm = MeasureSettledErrorCm(OwnerClient, Pooled, 20, NumOwnerFrames);
	const double ObserverErrorCm = MeasureSettledErrorCm(ObserverClient, Pooled, 20, NumObserverFrames);
	const int32 NumResimsSettled = CountClientResims() - NumResimsBeforeSettled;
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	LogValue(TEXT("ClientResimsInLastTwoSeconds"), NumResimsSettled);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumOwnerFrames > 0 && NumObserverFrames > 0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm && NumResimsSettled == 0,
		FString::Printf(TEXT("in its last use the owner has the body at most %.3f cm and the observer %.3f cm from the server's (tolerance %.1f cm) and the clients resimulated %d times in the last two seconds (none expected)"), OwnerErrorCm, ObserverErrorCm, ToleranceCm, NumResimsSettled));

	/** A body corrected over 10 m is corrected by the measured ping on the way: its client rows stay out of the hash of that form. */
	Recorder.AddRowsToHash(RecorderHash, Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pooled.Index), bMovedWhenPooled ? TConstArrayView<int32>() : MakeArrayView(&Pooled.Index, 1));
}

void FNetPhysFlowLifeSpec::RunParticleRecreated(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bByCollisionToggle)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysSafeScene Scene(Fixture);
	TArray<FNetPhysBodyId> Bodies;
	FNetPhysBodyParams BodyParams = MakeRestingBodyParams(0.0, 0.0);
	BodyParams.bHasSettings = true;
	BodyParams.Settings.bOverrideResimulationErrorPositionThreshold = true;
	BodyParams.Settings.ResimulationErrorPositionThreshold = 30.0f;
	if (!Scene.SetUp(*this, MakeFixtureOptions(Context), MakeArrayView(&BodyParams, 1), Bodies, [](IHost& Host) { Host.SpawnFloor(0.0f); }))
	{
		return;
	}
	const FNetPhysBodyId Body = Bodies[0];
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** Before: the body's own threshold of 30 cm is in force, so 20 cm off is left alone. */
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(20.0, 0.0, 0.0));
	Scene.TickServerSteps(45);
	const int32 NumResimsForSmallBefore = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(-20.0, 0.0, 0.0));
	Scene.TickServerSteps(15);
	if (!Check(*FString::Printf(TEXT("%s.Before"), Id), NumResimsForSmallBefore == 0, FString::Printf(TEXT("with its own threshold of 30 cm the owner does not resimulate for a body 20 cm off (%d resimulations)"), NumResimsForSmallBefore)))
	{
		return;
	}

	/** Every machine destroys the particle and creates another: by rebuilding the physics state, or by turning the collision off and on. */
	const int32 RecreateFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		if (bByCollisionToggle)
		{
			Host.SetBodySimulatePhysics(Body, WorldIndex, false);
			Host.SetBodyCollisionEnabled(Body, WorldIndex, false);
		}
		else
		{
			Host.RecreateBodyPhysicsState(Body, WorldIndex);
		}
	}
	if (bByCollisionToggle)
	{
		Scene.Tick(5);
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			Host.SetBodyCollisionEnabled(Body, WorldIndex, true);
			Host.SetBodySimulatePhysics(Body, WorldIndex, true);
		}
	}
	Scene.TickServerSteps(60);

	FNetPhysBodyStatus OwnerStatus;
	const bool bHasStatus = Host.GetStatus(Body, OwnerClient, OwnerStatus);
	FNetPhysStateRow OwnerRow;
	const bool bOwnerSimulates = GetLatestRow(OwnerWorld, Body, OwnerRow) && OwnerRow.ServerFrame > RecreateFrame + 50 && !OwnerRow.bKinematic;
	int32 NumFrames = 0;
	const double ErrorCm = MeasureSettledErrorCm(OwnerClient, Body, 20, NumFrames);
	Check(*FString::Printf(TEXT("%s.1"), Id), bOwnerSimulates && bHasStatus && OwnerStatus.bHasReplicationTarget && OwnerStatus.EffectiveMode == EPhysicsReplicationMode::Resimulation && NumFrames > 0 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("with its new particle the body simulates on the owner (%d), has a target (%d) in Resimulation (mode %d) and is at most %.3f cm from the server's; tolerance %.1f cm"),
			bOwnerSimulates ? 1 : 0, OwnerStatus.bHasReplicationTarget ? 1 : 0, static_cast<int32>(OwnerStatus.EffectiveMode), ErrorCm, ToleranceCm));

	/** After: the settings follow the new particle when 20 cm off is still left alone, and the flow works when 35 cm off is corrected once. */
	const int32 NumResimsAfter = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(20.0, 0.0, 0.0));
	Scene.TickServerSteps(45);
	const int32 NumResimsForSmallAfter = Recorder.NumResims(OwnerWorld) - NumResimsAfter;
	LogValue(TEXT("ResimsForSmallDivergenceAfter"), NumResimsForSmallAfter);
	Check(*FString::Printf(TEXT("%s.2"), Id), NumResimsForSmallAfter == 0,
		FString::Printf(TEXT("the body's own threshold of 30 cm is in force for the new particle: the owner resimulated %d times for a body 20 cm off (none expected)"), NumResimsForSmallAfter));

	const int32 NumResimsBeforeLarge = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(35.0, 0.0, 0.0));
	Scene.TickServerSteps(60);
	const int32 NumResimsForLarge = Recorder.NumResims(OwnerWorld) - NumResimsBeforeLarge;
	int32 NumFramesAfterLarge = 0;
	const double ErrorAfterLargeCm = MeasureSettledErrorCm(OwnerClient, Body, 20, NumFramesAfterLarge);
	LogValue(TEXT("ResimsForLargeDivergenceAfter"), NumResimsForLarge);
	LogValue(TEXT("ErrorAfterLargeDivergenceCm"), ErrorAfterLargeCm);
	Check(*FString::Printf(TEXT("%s.3"), Id), NumResimsForLarge >= 1 && NumFramesAfterLarge > 0 && ErrorAfterLargeCm <= ToleranceCm,
		FString::Printf(TEXT("the flow works on the new particle: the owner resimulated %d times for a body pushed past its threshold (at least once expected) and is at most %.3f cm from the server after; tolerance %.1f cm"), NumResimsForLarge, ErrorAfterLargeCm, ToleranceCm));

	Recorder.AddRowsToHash(RecorderHash, RecreateFrame);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
