// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysConsumerStand.h"
#include "NetPhysSafeScene.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Consumer, the cluster union and the geometry collection beside predicted bodies: a predicted pawn riding and breaking them, rigid state transitions, children added and removed at runtime, events across a resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerClusterSpec, "Consumer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FUnionSceneParams
	{
		EPhysicsReplicationMode Mode = EPhysicsReplicationMode::Resimulation;
		bool bEnableDamageFromCollision = false;
		bool bEnableGravity = true;
		int32 NumPieces = 4;
		float PieceSize = 100.0f;
		float DamageThreshold = 200000.0f;
		FVector FirstLocation = FVector(0.0, 0.0, 50.0);
		/** True: the scene has a second collection, a metre clear of the first and not in the union. */
		bool bWithSecond = false;
		FVector SecondLocation = FVector(0.0, 200.0, 50.0);
		bool bWithPawn = false;
		FVector PawnLocation = FVector(0.0, 0.0, 151.0);
		/** False: the first collection stays out of the union too. */
		bool bJoinFirst = true;
		/** False: the scene has no union at all. */
		bool bWithUnion = true;
	};

	struct FUnionScene
	{
		UE::NetPhysics::Tests::FNetPhysBodyId Union;
		UE::NetPhysics::Tests::FNetPhysBodyId Pawn;
		/** A free box 5 m from the union: a predicted body nothing touches. */
		UE::NetPhysics::Tests::FNetPhysBodyId Witness;
		UE::NetPhysics::Tests::FNetPhysCollectionId First;
		UE::NetPhysics::Tests::FNetPhysCollectionId Second;
	};

	/** Sets the fixture up with a floor, the collections, the union, a witness and the pawn of Params, and ticks until every world has them and the first collection is in the union; false when a set-up check failed. */
	bool SetUpUnionScene(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FUnionSceneParams& Params, FUnionScene& OutScene);
	/** Ticks until every world's union has the collection as its child (bChild) or none has it; OutNumFrames is how many engine frames that took. False after MaxFrames. */
	bool WaitForUnionChild(UE::NetPhysics::Tests::FNetPhysBodyId Union, UE::NetPhysics::Tests::FNetPhysCollectionId Collection, bool bChild, int32 MaxFrames, int32& OutNumFrames);
	void LogUnion(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Union);
	void LogCollection(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysCollectionId Collection);
	/** Logs the stages of Watch and checks Id: in no stage did a client resimulate more often than the storm bound. */
	void CheckNoStorm(const FString& Id, const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch);
	/** Logs the stages of Watch without judging them. */
	void LogStorm(const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch);
	/** Checks Id: every body of Bodies is within the convergence bound of the server's on both clients over the last ten server frames. */
	void CheckBodiesConverged(const FString& Id, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Bodies, TConstArrayView<const TCHAR*> Names, TConstArrayView<double> BoundsCm = TConstArrayView<double>());
	/** Feeds the recorder's rows into the hash; bServerRowsOnly leaves every client row out. */
	void HashRows(int32 BaseServerFrame, bool bServerRowsOnly);

	void RunUnionRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode);
	void RunCollectionRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);
	/** What a break case judges. */
	enum class EBreakJudge : uint8
	{
		/** The break reaches the clients, the pawn converges, no break event twice. */
		Break,
		/** What the clients show of the collection at the end: broken or whole, and which pieces are released. */
		Shown,
		/** Where the clients have the pieces at the end. */
		Placed,
		/** The resimulations the break costs. */
		Storm,
	};

	/** bUnion false: the pawn drives into a collection; true: into a union that takes damage from collisions and has the collection as its child. */
	void RunBreak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bUnion, EBreakJudge Judge);
	void RunTransitions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, bool bPrediction);
	/** bJudgeLeaving false: the children as they join and leave; true: the collection that left, on its own again, and the resimulations of the whole script. */
	void RunChildren(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, bool bJudgeLeaving);
	/** What a box child case runs with and judges. */
	enum class EBoxChild : uint8
	{
		/** The engine's settings as they are: the box becomes a child of the union. */
		Joins,
		/** The engine's settings as they are: the union refuses the box with a warning and is left as it was. */
		Refused,
		/** Single bodies created as clustered particles: the box becomes a child of the union. */
		JoinsAsClusteredParticle,
	};

	void RunBoxChild(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EBoxChild Judge);
	/** A union in Default that drifts awake is put a metre off its place on the owner. */
	void RunDefaultDrift(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);
	/** A witness is displaced on the owner two frames after the server adds a child to the union. bJudgeDelay false: it is corrected; true: no later than in the same script without the edit. */
	void RunEditDuringCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeDelay);
	/** Plays the displaced-witness script; bWithEdit false leaves the union alone. Returns false when the fixture could not run it. OutRestErrorCm is how far the owner has the witness from the server's at the end. */
	bool PlayDisplacedWitness(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bWithEdit, int32& OutFramesToFirstResim, double& OutRestErrorCm, int32& OutEditFramesAfterDisplace);
	void RunLyingAgainst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);
	void RunEventsAcrossResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAcrossEdit);
	/** The union loses a child and the owner asks for a replay of more frames than have passed since. */
	void RunResimAcrossRemoval(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id);

	static constexpr int32 OwnerClient = UE::NetPhysics::Tests::ConsumerStand::OwnerClient;
	static constexpr int32 ObserverClient = UE::NetPhysics::Tests::ConsumerStand::ObserverClient;
	static constexpr int32 ServerWorld = UE::NetPhysics::Tests::ConsumerStand::ServerWorld;
	static constexpr int32 OwnerWorld = UE::NetPhysics::Tests::ConsumerStand::OwnerWorld;
	static constexpr int32 ObserverWorld = UE::NetPhysics::Tests::ConsumerStand::ObserverWorld;
	/** A child the server adds to or takes out of a union is expected on every client within this many engine frames: the lag, one frame for the union's sync with its physics thread on each side, and as much again in reserve. */
	static constexpr int32 MaxFramesToReplicateChild = 30;
	static constexpr int32 RequestedDepth = 6;
	/** How far from the server's a client may have a union in Default that drifts, three seconds after it was a metre off: the union followed the server's within 4.2 cm before that in the first clean run, times 1.5. */
	static constexpr double MaxDefaultDriftErrorCm = 6.3;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysConsumerClusterSpec)

void FNetPhysConsumerClusterSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("CON-CLU-01a Predicted pawn riding a cluster union in Resimulation"), [this, Context]()
		{
			RunUnionRide(Context, TEXT("CON-CLU-01a"), EPhysicsReplicationMode::Resimulation);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-01b Predicted pawn riding a cluster union in PredictiveInterpolation"), [this, Context]()
		{
			RunUnionRide(Context, TEXT("CON-CLU-01b"), EPhysicsReplicationMode::PredictiveInterpolation);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-01c Predicted pawn riding a geometry collection the server moves"), [this, Context]()
		{
			RunCollectionRide(Context, TEXT("CON-CLU-01c"));
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("CON-CLU-01c")))
		{
			Case(TEXT("CON-CLU-01cr Predicted pawn riding a geometry collection the server moves, the pawn rests where the server has it"), [this, Context]()
			{
				RunCollectionRide(Context, TEXT("CON-CLU-01cr"));
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("CON-CLU-02a Predicted pawn breaking a geometry collection"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02a"), /*bUnion*/ false, EBreakJudge::Break);
		}, ENetPhysHostCapability::Pawn);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("CON-CLU-02a")))
		{
			Case(TEXT("CON-CLU-02ar Predicted pawn breaking a geometry collection, the pawn rests where the server has it"), [this, Context]()
			{
				RunBreak(Context, TEXT("CON-CLU-02ar"), /*bUnion*/ false, EBreakJudge::Break);
			}, ENetPhysHostCapability::Pawn);
		}

		Case(TEXT("CON-CLU-02b A geometry collection a predicted pawn broke is shown broken on every client"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02b"), /*bUnion*/ false, EBreakJudge::Shown);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02c The pieces of a geometry collection a predicted pawn broke rest where the server has them"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02c"), /*bUnion*/ false, EBreakJudge::Placed);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02d A predicted pawn breaking a geometry collection costs no resimulation storm"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02d"), /*bUnion*/ false, EBreakJudge::Storm);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02e Predicted pawn breaking a cluster union"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02e"), /*bUnion*/ true, EBreakJudge::Break);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02f A cluster union a predicted pawn broke is shown broken on every client"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02f"), /*bUnion*/ true, EBreakJudge::Shown);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02g The pieces of a cluster union a predicted pawn broke rest where the server has them"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02g"), /*bUnion*/ true, EBreakJudge::Placed);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-02h A predicted pawn breaking a cluster union costs no resimulation storm"), [this, Context]()
		{
			RunBreak(Context, TEXT("CON-CLU-02h"), /*bUnion*/ true, EBreakJudge::Storm);
		}, ENetPhysHostCapability::Pawn);

		Case(TEXT("CON-CLU-03a Rigid state transitions of a cluster union in Resimulation"), [this, Context]()
		{
			RunTransitions(Context, TEXT("CON-CLU-03a"), EPhysicsReplicationMode::Resimulation, /*bPrediction*/ true);
		}, ENetPhysHostCapability::Body);

		if (RestRule::HasRestCaseOfItsOwn(TEXT("CON-CLU-03a")))
		{
			Case(TEXT("CON-CLU-03ar Rigid state transitions of a cluster union in Resimulation, the union rests where the server has it"), [this, Context]()
			{
				RunTransitions(Context, TEXT("CON-CLU-03ar"), EPhysicsReplicationMode::Resimulation, /*bPrediction*/ true);
			}, ENetPhysHostCapability::Body);
		}

		Case(TEXT("CON-CLU-03b Rigid state transitions of a cluster union in PredictiveInterpolation"), [this, Context]()
		{
			RunTransitions(Context, TEXT("CON-CLU-03b"), EPhysicsReplicationMode::PredictiveInterpolation, /*bPrediction*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-03c Rigid state transitions of a cluster union in Default"), [this, Context]()
		{
			RunTransitions(Context, TEXT("CON-CLU-03c"), EPhysicsReplicationMode::Default, /*bPrediction*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-03d Rigid state transitions of a cluster union with physics prediction off"), [this, Context]()
		{
			RunTransitions(Context, TEXT("CON-CLU-03d"), EPhysicsReplicationMode::Default, /*bPrediction*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-03e A cluster union in Default that drifts off its place on a client is put right"), [this, Context]()
		{
			RunDefaultDrift(Context, TEXT("CON-CLU-03e"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04a Children added to and removed from a cluster union at runtime in Resimulation"), [this, Context]()
		{
			RunChildren(Context, TEXT("CON-CLU-04a"), EPhysicsReplicationMode::Resimulation, /*bJudgeLeaving*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04b Children added to and removed from a cluster union at runtime in PredictiveInterpolation"), [this, Context]()
		{
			RunChildren(Context, TEXT("CON-CLU-04b"), EPhysicsReplicationMode::PredictiveInterpolation, /*bJudgeLeaving*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04c A collection taken out of a cluster union in Resimulation is on its own again"), [this, Context]()
		{
			RunChildren(Context, TEXT("CON-CLU-04c"), EPhysicsReplicationMode::Resimulation, /*bJudgeLeaving*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04d A collection taken out of a cluster union in PredictiveInterpolation is on its own again"), [this, Context]()
		{
			RunChildren(Context, TEXT("CON-CLU-04d"), EPhysicsReplicationMode::PredictiveInterpolation, /*bJudgeLeaving*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04e A simulated box added to a cluster union becomes its child"), [this, Context]()
		{
			RunBoxChild(Context, TEXT("CON-CLU-04e"), EBoxChild::Joins);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04i A simulated box a cluster union cannot take is refused with a warning"), [this, Context]()
		{
			RunBoxChild(Context, TEXT("CON-CLU-04i"), EBoxChild::Refused);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04j A simulated box created as a clustered particle becomes a cluster union's child"), [this, Context]()
		{
			RunBoxChild(Context, TEXT("CON-CLU-04j"), EBoxChild::JoinsAsClusteredParticle);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04f A body displaced on a client while a cluster union is edited there is corrected"), [this, Context]()
		{
			RunEditDuringCorrection(Context, TEXT("CON-CLU-04f"), /*bJudgeDelay*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04g A cluster union edit does not delay the correction of another body"), [this, Context]()
		{
			RunEditDuringCorrection(Context, TEXT("CON-CLU-04g"), /*bJudgeDelay*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-04h A geometry collection lying against a cluster union in Resimulation costs no resimulation"), [this, Context]()
		{
			RunLyingAgainst(Context, TEXT("CON-CLU-04h"));
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-05a Child events of a cluster union across a resim"), [this, Context]()
		{
			RunEventsAcrossResim(Context, TEXT("CON-CLU-05a"), /*bAcrossEdit*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-05b A resim requested across a cluster union edit"), [this, Context]()
		{
			RunEventsAcrossResim(Context, TEXT("CON-CLU-05b"), /*bAcrossEdit*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("CON-CLU-05c A resim requested from before a cluster union lost a child does not bring the child back"), [this, Context]()
		{
			RunResimAcrossRemoval(Context, TEXT("CON-CLU-05c"));
		}, ENetPhysHostCapability::Body);
	});
}

bool FNetPhysConsumerClusterSpec::SetUpUnionScene(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options, const FUnionSceneParams& Params, FUnionScene& OutScene)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	FNetPhysCollectionParams CollectionParams;
	CollectionParams.Mode = Params.Mode;
	CollectionParams.NumPieces = Params.NumPieces;
	CollectionParams.PieceSize = Params.PieceSize;
	CollectionParams.DamageThreshold = Params.DamageThreshold;
	CollectionParams.bEnableGravity = Params.bEnableGravity;
	CollectionParams.Location = Params.FirstLocation;
	OutScene.First = Host.SpawnCollection(CollectionParams);
	if (Params.bWithSecond)
	{
		CollectionParams.Location = Params.SecondLocation;
		OutScene.Second = Host.SpawnCollection(CollectionParams);
	}
	FNetPhysBodyParams WitnessParams;
	WitnessParams.Location = FVector(0.0, 500.0, 51.0);
	OutScene.Witness = Host.SpawnBody(WitnessParams);
	if (Params.bWithUnion)
	{
		FNetPhysClusterUnionParams UnionParams;
		UnionParams.Mode = Params.Mode;
		UnionParams.Location = Params.FirstLocation;
		UnionParams.bEnableDamageFromCollision = Params.bEnableDamageFromCollision;
		OutScene.Union = Host.SpawnClusterUnion(UnionParams);
	}
	if (Params.bWithPawn)
	{
		OutScene.Pawn = Host.SpawnPawn(Params.PawnLocation, OwnerClient);
	}
	const bool bSpawned = OutScene.First.IsValid() && OutScene.Witness.IsValid() && (!Params.bWithSecond || OutScene.Second.IsValid()) && (!Params.bWithUnion || OutScene.Union.IsValid()) && (!Params.bWithPawn || OutScene.Pawn.IsValid());
	if (!Check(TEXT("Setup.Spawn"), bSpawned, TEXT("the host spawned the collections, the union, the witness and the pawn of the scene")))
	{
		return false;
	}
	/** Without physics prediction no client is given a tick offset: the worlds then only have to hold the bodies. */
	const bool bPrediction = Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction;
	if ((bPrediction && !Fixture.TickUntilSynced()) || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FUnionScene Scene = OutScene;
	const bool bSecond = Params.bWithSecond;
	const bool bPawn = Params.bWithPawn;
	const bool bAllThere = Fixture.TickUntil([this, &Host, Scene, bSecond, bPawn]()
	{
		bool bAll = !bPawn || Host.IsPawnControlledByOwner(Scene.Pawn);
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysCollectionState First = Host.GetCollectionState(Scene.First, WorldIndex);
			bAll &= First.bExists && First.bHasPhysicsState;
			if (bSecond)
			{
				const FNetPhysCollectionState Second = Host.GetCollectionState(Scene.Second, WorldIndex);
				bAll &= Second.bExists && Second.bHasPhysicsState;
			}
		}
		return bAll;
	}, 120);
	if (!Check(TEXT("Setup.Collections"), bAllThere, TEXT("every world has the collections with their physics state, and the owner controls its pawn, within 120 engine frames")))
	{
		return false;
	}
	if (!Fixture.TickPhysicsFrames(30))
	{
		return false;
	}
	if (Params.bWithUnion && Params.bJoinFirst)
	{
		Host.AddClusterUnionCollection(OutScene.Union, ServerWorld, OutScene.First);
		int32 NumFrames = 0;
		const bool bJoined = WaitForUnionChild(OutScene.Union, OutScene.First, /*bChild*/ true, 120, NumFrames);
		LogValue(TEXT("Setup.FramesUntilChild"), NumFrames);
		if (!Check(TEXT("Setup.Child"), bJoined, FString::Printf(TEXT("every world's union has the first collection as its child %d engine frames after the server added it (120 at most expected)"), NumFrames)))
		{
			return false;
		}
		return Fixture.TickPhysicsFrames(30);
	}
	return true;
}

bool FNetPhysConsumerClusterSpec::WaitForUnionChild(UE::NetPhysics::Tests::FNetPhysBodyId Union, UE::NetPhysics::Tests::FNetPhysCollectionId Collection, bool bChild, int32 MaxFrames, int32& OutNumFrames)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	const int32 StartEngineFrame = Fixture.GetEngineFrame();
	auto IsThere = [this, &Host, Union, Collection, bChild]()
	{
		bool bAll = true;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			bAll &= (Host.GetClusterUnionState(Union, WorldIndex).FindCollection(Collection.Index) != INDEX_NONE) == bChild;
		}
		return bAll;
	};
	const bool bThere = IsThere() || Fixture.TickUntil(IsThere, MaxFrames);
	OutNumFrames = Fixture.GetEngineFrame() - StartEngineFrame;
	return bThere;
}

void FNetPhysConsumerClusterSpec::LogUnion(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysBodyId Union)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysClusterUnionState State = Fixture.GetHost().GetClusterUnionState(Union, WorldIndex);
		const FString Prefix = FString::Printf(TEXT("%s.Union.%s"), Tag, ConsumerStand::GetWorldName(WorldIndex));
		LogValue(*(Prefix + TEXT(".RigidState")), static_cast<double>(State.RigidState));
		LogValue(*(Prefix + TEXT(".ReplicatedRigidState")), static_cast<double>(State.ReplicatedRigidState));
		LogValue(*(Prefix + TEXT(".ChildMask")), static_cast<double>(ConsumerStand::GetChildMask(State)));
		LogValue(*(Prefix + TEXT(".NumChildComponents")), State.NumChildComponents);
		LogValue(*(Prefix + TEXT(".AddedEvents")), State.NumAddedEvents);
		LogValue(*(Prefix + TEXT(".RemovedEvents")), State.NumRemovedEvents);
		LogValue(*(Prefix + TEXT(".X")), State.Transform.GetLocation().X);
		LogValue(*(Prefix + TEXT(".Y")), State.Transform.GetLocation().Y);
		LogValue(*(Prefix + TEXT(".Z")), State.Transform.GetLocation().Z);
	}
}

void FNetPhysConsumerClusterSpec::LogCollection(const TCHAR* Tag, UE::NetPhysics::Tests::FNetPhysCollectionId Collection)
{
	using namespace UE::NetPhysics::Tests;

	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		const FNetPhysCollectionState State = Fixture.GetHost().GetCollectionState(Collection, WorldIndex);
		const FVector Centre = ConsumerStand::GetPieceCentre(State);
		const FString Prefix = FString::Printf(TEXT("%s.Collection%d.%s"), Tag, Collection.Index, ConsumerStand::GetWorldName(WorldIndex));
		LogValue(*(Prefix + TEXT(".RootBroken")), State.bRootBroken ? 1.0 : 0.0);
		LogValue(*(Prefix + TEXT(".RootActive")), State.bRootActive ? 1.0 : 0.0);
		LogValue(*(Prefix + TEXT(".ReleasedMask")), static_cast<double>(ConsumerStand::GetReleasedMask(State)));
		LogValue(*(Prefix + TEXT(".BreakEvents")), State.NumBreakEvents);
		LogValue(*(Prefix + TEXT(".X")), Centre.X);
		LogValue(*(Prefix + TEXT(".Y")), Centre.Y);
		LogValue(*(Prefix + TEXT(".Z")), Centre.Z);
	}
}

void FNetPhysConsumerClusterSpec::LogStorm(const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch)
{
	for (int32 StageIndex = 0; StageIndex < Watch.Names.Num(); ++StageIndex)
	{
		LogValue(*FString::Printf(TEXT("Resims.%s.Owner"), *Watch.Names[StageIndex]), Watch.NumOwnerResims[StageIndex]);
		LogValue(*FString::Printf(TEXT("Resims.%s.Observer"), *Watch.Names[StageIndex]), Watch.NumObserverResims[StageIndex]);
	}
	LogValue(TEXT("WorstResimsPerSecond"), Watch.WorstRate);
}

void FNetPhysConsumerClusterSpec::CheckNoStorm(const FString& Id, const UE::NetPhysics::Tests::ConsumerStand::FStormWatch& Watch)
{
	using namespace UE::NetPhysics::Tests;

	LogStorm(Watch);
	Check(*Id, Watch.WorstRate <= ConsumerStand::StormResimsPerSecond,
		FString::Printf(TEXT("owner and observer resimulated, stage by stage: %s (at most %.0f per second in any stage expected: no resimulation storm)"), *Watch.Describe(), ConsumerStand::StormResimsPerSecond));
}

void FNetPhysConsumerClusterSpec::CheckBodiesConverged(const FString& Id, TConstArrayView<UE::NetPhysics::Tests::FNetPhysBodyId> Bodies, TConstArrayView<const TCHAR*> Names, TConstArrayView<double> BoundsCm)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	bool bConverged = true;
	FString Measured;
	for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
	{
		const double OwnerCm = ConsumerStand::MeasureRestError(Recorder, OwnerWorld, Bodies[BodyIndex]);
		const double ObserverCm = ConsumerStand::MeasureRestError(Recorder, ObserverWorld, Bodies[BodyIndex]);
		LogValue(*FString::Printf(TEXT("Rest.%s.OwnerCm"), Names[BodyIndex]), OwnerCm);
		LogValue(*FString::Printf(TEXT("Rest.%s.ObserverCm"), Names[BodyIndex]), ObserverCm);
		/** Without a bound of its own a body is held to the rest rule. */
		const double BoundCm = BoundsCm.IsValidIndex(BodyIndex) ? BoundsCm[BodyIndex] : RestRule::RestCm;
		bConverged &= OwnerCm >= 0.0 && ObserverCm >= 0.0 && OwnerCm <= BoundCm && ObserverCm <= BoundCm;
		Measured += FString::Printf(TEXT("%s%s %.2f cm on the owner and %.2f cm on the observer (at most %.0f cm)"), BodyIndex > 0 ? TEXT(", ") : TEXT(""), Names[BodyIndex], OwnerCm, ObserverCm, BoundCm);
	}
	Check(*Id, bConverged, FString::Printf(TEXT("over the last ten server frames the clients have, farthest from the server's: %s"), *Measured));
}

void FNetPhysConsumerClusterSpec::HashRows(int32 BaseServerFrame, bool bServerRowsOnly)
{
	TArray<int32> Skipped;
	for (int32 BodyIndex = 0; bServerRowsOnly && BodyIndex < Fixture.GetHost().NumBodies(); ++BodyIndex)
	{
		Skipped.Add(BodyIndex);
	}
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, Skipped);
}

void FNetPhysConsumerClusterSpec::RunUnionRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode)
{
	using namespace UE::NetPhysics::Tests;

	/** A collection of four cubes of a metre in a row is the union's only child; the pawn stands on its middle. */
	FUnionSceneParams Params;
	Params.Mode = Mode;
	Params.bWithPawn = true;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	LogUnion(TEXT("Start"), Scene.Union);

	/** Every machine pushes the union along the row for a second with the same force on the same server frames: nothing diverges by itself. */
	const int32 PushFrame = Safe.PickFutureServerFrame(10);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Scene.Union.Index;
	Push.Acceleration = FVector(1000.0, 0.0, 0.0);
	Push.StartServerFrame = PushFrame;
	Push.EndServerFrame = PushFrame + 30;
	Recorder.AddScriptedForce(Push);

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Scene.Pawn, TEXT("Pawn"));
	Scenario.Track(Scene.Union, TEXT("Union"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	FNetPhysStateRow UnionStart;
	FNetPhysStateRow PawnStart;
	const bool bHasStart = ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Union, UnionStart) && ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Pawn, PawnStart);

	ConsumerStand::FRide Rides[ConsumerStand::NumWorlds];
	auto TickRide = [this, &Scenario, &Host, &Rides, Scene](int32 NumFrames)
	{
		for (int32 FrameIndex = 0; FrameIndex < NumFrames; ++FrameIndex)
		{
			Scenario.Tick(1);
			for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
			{
				FNetPhysRenderedPose PawnPose;
				FNetPhysRenderedPose UnionPose;
				if (Host.GetRenderedPose(Scene.Pawn, WorldIndex, PawnPose) && Host.GetRenderedPose(Scene.Union, WorldIndex, UnionPose))
				{
					Rides[WorldIndex].AddSample(PawnPose.Position, UnionPose.Position);
				}
			}
		}
	};
	Scenario.BeginPhase(TEXT("ride"));
	TickRide(100);
	Watch.EndStage(Fixture, TEXT("ride"));
	const int32 NumOwnerResimsInRide = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResimsInRide = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	FNetPhysStateRow UnionAfterRide;
	FNetPhysStateRow PawnAfterRide;
	const bool bHasAfterRide = ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Union, UnionAfterRide) && ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Pawn, PawnAfterRide);
	/** Then the pawn drives a third of a second along the union and stops on it. */
	Scenario.BeginPhase(TEXT("walk"));
	Host.SetPawnMoveInput(Scene.Pawn, FVector2D(0.5, 0.0));
	TickRide(10);
	Host.SetPawnMoveInput(Scene.Pawn, FVector2D::ZeroVector);
	TickRide(50);
	Watch.EndStage(Fixture, TEXT("walk"));
	Scenario.BeginPhase(TEXT("tail"));
	TickRide(90);
	Watch.EndStage(Fixture, TEXT("tail"));
	Scenario.EndPhase();
	LogUnion(TEXT("End"), Scene.Union);
	LogCollection(TEXT("End"), Scene.First);

	const double UnionTravelCm = bHasStart && bHasAfterRide ? UnionAfterRide.Position.X - UnionStart.Position.X : 0.0;
	const double PawnTravelCm = bHasStart && bHasAfterRide ? PawnAfterRide.Position.X - PawnStart.Position.X : 0.0;
	LogValue(TEXT("ServerUnionTravelCm"), UnionTravelCm);
	LogValue(TEXT("ServerPawnTravelCm"), PawnTravelCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), UnionTravelCm >= 50.0 && PawnTravelCm >= 50.0, FString::Printf(TEXT("on the server the push took the union %.1f cm and the pawn on it %.1f cm (50 cm or more of each expected)"), UnionTravelCm, PawnTravelCm)))
	{
		return;
	}

	double MaxSlipCm = 0.0;
	double MaxLiftCm = 0.0;
	bool bAllSampled = true;
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderSlipCm"), WorldIndex), Rides[WorldIndex].MaxSlipCm);
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderLiftCm"), WorldIndex), Rides[WorldIndex].MaxLiftCm);
		MaxSlipCm = FMath::Max(MaxSlipCm, Rides[WorldIndex].MaxSlipCm);
		MaxLiftCm = FMath::Max(MaxLiftCm, Rides[WorldIndex].MaxLiftCm);
		bAllSampled &= Rides[WorldIndex].NumSamples > 0;
	}
	/** The pawn starts on the middle of a row 400 cm long and 100 cm wide: 150 cm along the row keeps all of it over the row. */
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), bAllSampled && MaxSlipCm <= 150.0 && MaxLiftCm <= 10.0,
		FString::Printf(TEXT("as drawn, the pawn is at most %.1f cm from its first place on the union and %.2f cm off its riding height, over server, owner and observer (at most 150 cm and 10 cm expected: the pawn stays on the union)"), MaxSlipCm, MaxLiftCm));

	LogValue(TEXT("OwnerResimsInRide"), NumOwnerResimsInRide);
	LogValue(TEXT("ObserverResimsInRide"), NumObserverResimsInRide);
	if (Mode == EPhysicsReplicationMode::Resimulation)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("2")), NumOwnerResimsInRide == 0 && NumObserverResimsInRide == 0,
			FString::Printf(TEXT("while the union carried the standing pawn the owner resimulated %d times and the observer %d times (none expected: every machine applies the same push on the same frames)"), NumOwnerResimsInRide, NumObserverResimsInRide));
	}
	CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("3")), Watch);
	const FNetPhysBodyId Bodies[] = { Scene.Pawn, Scene.Union };
	const TCHAR* const Names[] = { TEXT("Pawn"), TEXT("Union") };
	/** The pawn rides the union: where it ends follows how the clients correct the union. */
	const double BoundsCm[] = { ConsumerStand::GetRestBoundCm(Mode), ConsumerStand::GetRestBoundCm(Mode) };
	CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("4")), Bodies, Names, BoundsCm);
	const FNetPhysCollectionState ServerCollection = Host.GetCollectionState(Scene.First, ServerWorld);
	const double OwnerPieceCm = ConsumerStand::MeasurePieceError(ServerCollection, Host.GetCollectionState(Scene.First, OwnerWorld));
	const double ObserverPieceCm = ConsumerStand::MeasurePieceError(ServerCollection, Host.GetCollectionState(Scene.First, ObserverWorld));
	LogValue(TEXT("OwnerPieceErrorCm"), OwnerPieceCm);
	LogValue(TEXT("ObserverPieceErrorCm"), ObserverPieceCm);
	Check(*ConsumerStand::MakeId(Id, TEXT("5")), OwnerPieceCm <= ConsumerStand::GetRestBoundCm(Mode) && ObserverPieceCm <= ConsumerStand::GetRestBoundCm(Mode),
		FString::Printf(TEXT("at the end the piece of the union's child farthest from the server's is %.2f cm off on the owner and %.2f cm on the observer, as drawn (at most %.0f cm expected)"), OwnerPieceCm, ObserverPieceCm, ConsumerStand::GetRestBoundCm(Mode)));
	HashRows(StartFrame, Mode != EPhysicsReplicationMode::Resimulation);
}

void FNetPhysConsumerClusterSpec::RunCollectionRide(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	FUnionSceneParams Params;
	Params.bWithPawn = true;
	Params.bWithUnion = false;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Scene.Pawn, TEXT("Pawn"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	const FVector CollectionStart = ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, ServerWorld));
	FNetPhysStateRow PawnStart;
	const bool bHasStart = ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Pawn, PawnStart);

	/** The server alone gives the collection a velocity along its row: a collection is no predicted body, the clients hear of it through the collection's own replication. */
	Host.ApplyCollectionLinearVelocity(Scene.First, ServerWorld, INDEX_NONE, FVector(400.0, 0.0, 0.0));
	ConsumerStand::FRide Rides[ConsumerStand::NumWorlds];
	Scenario.BeginPhase(TEXT("ride"));
	for (int32 FrameIndex = 0; FrameIndex < 90; ++FrameIndex)
	{
		Scenario.Tick(1);
		for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
		{
			FNetPhysRenderedPose PawnPose;
			const FNetPhysCollectionState Collection = Host.GetCollectionState(Scene.First, WorldIndex);
			if (Host.GetRenderedPose(Scene.Pawn, WorldIndex, PawnPose) && Collection.bExists)
			{
				Rides[WorldIndex].AddSample(PawnPose.Position, ConsumerStand::GetPieceCentre(Collection));
			}
		}
	}
	Watch.EndStage(Fixture, TEXT("ride"));
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Watch.EndStage(Fixture, TEXT("tail"));
	Scenario.EndPhase();
	LogCollection(TEXT("End"), Scene.First);

	const FNetPhysCollectionState ServerCollection = Host.GetCollectionState(Scene.First, ServerWorld);
	const double CollectionTravelCm = ConsumerStand::GetPieceCentre(ServerCollection).X - CollectionStart.X;
	FNetPhysStateRow PawnEnd;
	const double PawnTravelCm = bHasStart && ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Pawn, PawnEnd) ? PawnEnd.Position.X - PawnStart.Position.X : 0.0;
	LogValue(TEXT("ServerCollectionTravelCm"), CollectionTravelCm);
	LogValue(TEXT("ServerPawnTravelCm"), PawnTravelCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), CollectionTravelCm >= 50.0 && PawnTravelCm >= 25.0 && !ServerCollection.bRootBroken,
		FString::Printf(TEXT("on the server the collection slid %.1f cm, whole, and took the pawn on it %.1f cm (50 cm and 25 cm or more expected)"), CollectionTravelCm, PawnTravelCm)))
	{
		return;
	}
	double MaxSlipCm = 0.0;
	double MaxLiftCm = 0.0;
	for (int32 WorldIndex = 0; WorldIndex < ConsumerStand::NumWorlds; ++WorldIndex)
	{
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderSlipCm"), WorldIndex), Rides[WorldIndex].MaxSlipCm);
		LogValue(*ConsumerStand::MakeKey(TEXT("RiderLiftCm"), WorldIndex), Rides[WorldIndex].MaxLiftCm);
		MaxSlipCm = FMath::Max(MaxSlipCm, Rides[WorldIndex].MaxSlipCm);
		MaxLiftCm = FMath::Max(MaxLiftCm, Rides[WorldIndex].MaxLiftCm);
	}
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), MaxSlipCm <= 150.0 && MaxLiftCm <= 10.0,
		FString::Printf(TEXT("as drawn, the pawn is at most %.1f cm from its first place on the collection and %.2f cm off its riding height, over server, owner and observer (at most 150 cm and 10 cm expected: the pawn stays on the collection)"), MaxSlipCm, MaxLiftCm));
	CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("2")), Watch);
	const FNetPhysBodyId Bodies[] = { Scene.Pawn };
	const TCHAR* const Names[] = { TEXT("Pawn") };
	if (RestRule::IsJudgedHere(Id))
	{
		CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("3")), Bodies, Names);
	}
	LogValue(TEXT("OwnerPieceErrorCm"), ConsumerStand::MeasurePieceError(ServerCollection, Host.GetCollectionState(Scene.First, OwnerWorld)));
	LogValue(TEXT("ObserverPieceErrorCm"), ConsumerStand::MeasurePieceError(ServerCollection, Host.GetCollectionState(Scene.First, ObserverWorld)));
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

void FNetPhysConsumerClusterSpec::RunBreak(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bUnion, EBreakJudge Judge)
{
	using namespace UE::NetPhysics::Tests;

	/** Two cubes of half a metre in a row across the pawn's way, 2 m ahead of it, released from their cluster at a strain a pawn at speed gives and their own weight does not. */
	FUnionSceneParams Params;
	Params.NumPieces = 2;
	Params.PieceSize = 50.0f;
	Params.DamageThreshold = 30000.0f;
	Params.FirstLocation = FVector(0.0, 150.0, 25.0);
	Params.bWithPawn = true;
	Params.PawnLocation = FVector(0.0, -150.0, 51.0);
	Params.bWithUnion = bUnion;
	Params.bEnableDamageFromCollision = true;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysCollectionState ServerStart = Host.GetCollectionState(Scene.First, ServerWorld);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Whole")), !ServerStart.bRootBroken && ServerStart.NumReleased() == 0, TEXT("before the pawn drives the server's collection is whole")))
	{
		return;
	}

	FNetPhysScenario Scenario(Fixture, *this, GetTestFullName());
	Scenario.Track(Scene.Pawn, TEXT("Pawn"));
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	const int32 StartEngineFrame = Fixture.GetEngineFrame();
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	/** The pawn is driven for a second, then left alone for three, then everything is given three more to rest. */
	Scenario.BeginPhase(TEXT("drive"));
	Host.SetPawnMoveInput(Scene.Pawn, FVector2D(0.0, 1.0));
	int32 BreakEngineFrame = INDEX_NONE;
	int32 ShownEngineFrame = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 120; ++FrameIndex)
	{
		if (FrameIndex == 30)
		{
			Host.SetPawnMoveInput(Scene.Pawn, FVector2D::ZeroVector);
			Watch.EndStage(Fixture, TEXT("drive"));
			Scenario.BeginPhase(TEXT("after"));
		}
		Scenario.Tick(1);
		if (BreakEngineFrame == INDEX_NONE && Host.GetCollectionState(Scene.First, ServerWorld).NumReleased() > 0)
		{
			BreakEngineFrame = Fixture.GetEngineFrame();
		}
		if (BreakEngineFrame != INDEX_NONE && ShownEngineFrame == INDEX_NONE && Host.GetCollectionState(Scene.First, OwnerWorld).NumReleased() > 0 && Host.GetCollectionState(Scene.First, ObserverWorld).NumReleased() > 0)
		{
			ShownEngineFrame = Fixture.GetEngineFrame();
		}
	}
	Watch.EndStage(Fixture, TEXT("after"));
	Scenario.BeginPhase(TEXT("tail"));
	Scenario.Tick(90);
	Watch.EndStage(Fixture, TEXT("tail"));
	Scenario.EndPhase();
	LogCollection(TEXT("End"), Scene.First);
	if (bUnion)
	{
		LogUnion(TEXT("End"), Scene.Union);
	}

	const FNetPhysCollectionState ServerEnd = Host.GetCollectionState(Scene.First, ServerWorld);
	const FNetPhysCollectionState OwnerEnd = Host.GetCollectionState(Scene.First, OwnerWorld);
	const FNetPhysCollectionState ObserverEnd = Host.GetCollectionState(Scene.First, ObserverWorld);
	LogValue(TEXT("BreakEngineFrame"), BreakEngineFrame == INDEX_NONE ? -1 : BreakEngineFrame - StartEngineFrame);
	LogValue(TEXT("FramesUntilShownOnClients"), (BreakEngineFrame == INDEX_NONE || ShownEngineFrame == INDEX_NONE) ? -1 : ShownEngineFrame - BreakEngineFrame);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), BreakEngineFrame != INDEX_NONE && ServerEnd.NumReleased() > 0,
		FString::Printf(TEXT("on the server the pawn's impact released %d of the collection's %d pieces from their cluster (one or more expected)"), ServerEnd.NumReleased(), ServerEnd.Pieces.Num())))
	{
		return;
	}
	const uint32 ServerMask = ConsumerStand::GetReleasedMask(ServerEnd);
	const uint32 OwnerMask = ConsumerStand::GetReleasedMask(OwnerEnd);
	const uint32 ObserverMask = ConsumerStand::GetReleasedMask(ObserverEnd);
	const double OwnerPieceCm = ConsumerStand::MeasurePieceError(ServerEnd, OwnerEnd);
	const double ObserverPieceCm = ConsumerStand::MeasurePieceError(ServerEnd, ObserverEnd);
	LogValue(TEXT("OwnerPieceErrorCm"), OwnerPieceCm);
	LogValue(TEXT("ObserverPieceErrorCm"), ObserverPieceCm);
	if (Judge == EBreakJudge::Shown)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), OwnerEnd.bRootBroken == ServerEnd.bRootBroken && ObserverEnd.bRootBroken == ServerEnd.bRootBroken && OwnerMask == ServerMask && ObserverMask == ServerMask,
			FString::Printf(TEXT("at the end the server shows the collection's root %s with pieces %u released, the owner %s with %u, the observer %s with %u (the same on all three expected)"),
				ServerEnd.bRootBroken ? TEXT("broken") : TEXT("whole"), ServerMask, OwnerEnd.bRootBroken ? TEXT("broken") : TEXT("whole"), OwnerMask, ObserverEnd.bRootBroken ? TEXT("broken") : TEXT("whole"), ObserverMask));
		/** The physics thread behind what is shown: a cluster the server took out of its simulation is out of a client's too, and touches nothing there. */
		const FNetPhysCollectionPhysicsState ServerPhysics = Host.GetCollectionPhysicsState(Scene.First, ServerWorld);
		const FNetPhysCollectionPhysicsState OwnerPhysics = Host.GetCollectionPhysicsState(Scene.First, OwnerWorld);
		const FNetPhysCollectionPhysicsState ObserverPhysics = Host.GetCollectionPhysicsState(Scene.First, ObserverWorld);
		LogValue(TEXT("ServerPhysicsRootDisabled"), ServerPhysics.bRootDisabled ? 1.0 : 0.0);
		LogValue(TEXT("OwnerPhysicsRootDisabled"), OwnerPhysics.bRootDisabled ? 1.0 : 0.0);
		LogValue(TEXT("OwnerPhysicsRootContacts"), OwnerPhysics.NumRootContacts);
		LogValue(TEXT("ObserverPhysicsRootDisabled"), ObserverPhysics.bRootDisabled ? 1.0 : 0.0);
		LogValue(TEXT("ObserverPhysicsRootContacts"), ObserverPhysics.NumRootContacts);
		const bool bOwnerRootAsServer = OwnerPhysics.bValid && OwnerPhysics.bRootDisabled == ServerPhysics.bRootDisabled && (!OwnerPhysics.bRootDisabled || OwnerPhysics.NumRootContacts == 0);
		const bool bObserverRootAsServer = ObserverPhysics.bValid && ObserverPhysics.bRootDisabled == ServerPhysics.bRootDisabled && (!ObserverPhysics.bRootDisabled || ObserverPhysics.NumRootContacts == 0);
		Check(*ConsumerStand::MakeId(Id, TEXT("3")), ServerPhysics.bValid && ServerPhysics.bRootDisabled && bOwnerRootAsServer && bObserverRootAsServer,
			FString::Printf(TEXT("on the physics thread the collection's cluster is %s the simulation on the server, %s it with %d contacts on the owner and %s it with %d contacts on the observer (out of it on all three, with no contact, expected)"),
				ServerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysics.NumRootContacts, ObserverPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), ObserverPhysics.NumRootContacts));
		if (bUnion)
		{
			const uint32 ServerChildren = ConsumerStand::GetChildMask(Host.GetClusterUnionState(Scene.Union, ServerWorld));
			const uint32 OwnerChildren = ConsumerStand::GetChildMask(Host.GetClusterUnionState(Scene.Union, OwnerWorld));
			const uint32 ObserverChildren = ConsumerStand::GetChildMask(Host.GetClusterUnionState(Scene.Union, ObserverWorld));
			Check(*ConsumerStand::MakeId(Id, TEXT("2")), OwnerChildren == ServerChildren && ObserverChildren == ServerChildren,
				FString::Printf(TEXT("at the end the union has the children %u on the server, %u on the owner and %u on the observer (the same on all three expected)"), ServerChildren, OwnerChildren, ObserverChildren));
		}
	}
	else if (Judge == EBreakJudge::Placed)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), OwnerPieceCm <= RestRule::RestCm && ObserverPieceCm <= RestRule::RestCm,
			FString::Printf(TEXT("at the end the piece farthest from the server's is %.2f cm off on the owner and %.2f cm on the observer, as drawn (at most %.0f cm expected)"), OwnerPieceCm, ObserverPieceCm, RestRule::RestCm));
	}
	else if (Judge == EBreakJudge::Storm)
	{
		CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("1")), Watch);
	}
	else
	{
		LogStorm(Watch);
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), ShownEngineFrame != INDEX_NONE && ShownEngineFrame - BreakEngineFrame <= MaxFramesToReplicateChild,
			FString::Printf(TEXT("both clients show a released piece %d engine frames after the server does (at most %d expected)"), ShownEngineFrame == INDEX_NONE ? -1 : ShownEngineFrame - BreakEngineFrame, MaxFramesToReplicateChild));
		const FNetPhysBodyId Bodies[] = { Scene.Pawn };
		const TCHAR* const Names[] = { TEXT("Pawn") };
		if (RestRule::IsJudgedHere(Id))
		{
			CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("2")), Bodies, Names);
		}
		/** Break events across the pawn's resimulations: the clients resimulate after the break reached them, and their game threads are told of no break twice. */
		Check(*ConsumerStand::MakeId(Id, TEXT("3")), OwnerEnd.NumBreakEvents >= 1 && ObserverEnd.NumBreakEvents >= 1 && OwnerEnd.NumBreakEvents <= ServerEnd.NumBreakEvents && ObserverEnd.NumBreakEvents <= ServerEnd.NumBreakEvents,
			FString::Printf(TEXT("the game thread was told of %d breaks on the server, %d on the owner and %d on the observer (on a client at least one and no more than on the server expected: no break told twice)"),
				ServerEnd.NumBreakEvents, OwnerEnd.NumBreakEvents, ObserverEnd.NumBreakEvents));
	}
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

void FNetPhysConsumerClusterSpec::RunTransitions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, bool bPrediction)
{
	using namespace UE::NetPhysics::Tests;

	/** A union that floats: nothing but its own rigid state stops it. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.bEnablePhysicsPrediction = bPrediction;
	FUnionSceneParams Params;
	Params.Mode = Mode;
	Params.bEnableGravity = false;
	Params.FirstLocation = FVector(0.0, 0.0, 300.0);
	FUnionScene Scene;
	if (!SetUpUnionScene(Options, Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	LogUnion(TEXT("Start"), Scene.Union);
	auto AreClients = [this, &Host, Scene](ENetPhysRigidState RigidState)
	{
		return Host.GetClusterUnionState(Scene.Union, OwnerWorld).RigidState == RigidState && Host.GetClusterUnionState(Scene.Union, ObserverWorld).RigidState == RigidState;
	};

	/** The server makes the union kinematic and dynamic again. */
	Host.SetClusterUnionRigidState(Scene.Union, ServerWorld, ENetPhysRigidState::Kinematic);
	int32 EngineFrameBefore = Fixture.GetEngineFrame();
	const bool bKinematic = Fixture.TickUntil([&AreClients]() { return AreClients(ENetPhysRigidState::Kinematic); }, 90);
	const int32 FramesToKinematic = Fixture.GetEngineFrame() - EngineFrameBefore;
	LogValue(TEXT("FramesToKinematic"), FramesToKinematic);
	LogUnion(TEXT("Kinematic"), Scene.Union);
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), bKinematic && FramesToKinematic <= MaxFramesToReplicateChild,
		FString::Printf(TEXT("the union is kinematic on both clients %d engine frames after the server made it kinematic (at most %d expected)"), FramesToKinematic, MaxFramesToReplicateChild));
	Fixture.TickFrames(10);
	Host.SetClusterUnionRigidState(Scene.Union, ServerWorld, ENetPhysRigidState::Dynamic);
	EngineFrameBefore = Fixture.GetEngineFrame();
	const bool bDynamic = Fixture.TickUntil([&AreClients]() { return AreClients(ENetPhysRigidState::Dynamic); }, 90);
	const int32 FramesToDynamic = Fixture.GetEngineFrame() - EngineFrameBefore;
	LogValue(TEXT("FramesToDynamic"), FramesToDynamic);
	LogUnion(TEXT("Dynamic"), Scene.Union);
	Check(*ConsumerStand::MakeId(Id, TEXT("2")), bDynamic && FramesToDynamic <= MaxFramesToReplicateChild,
		FString::Printf(TEXT("the union is dynamic on both clients %d engine frames after the server made it dynamic again (at most %d expected)"), FramesToDynamic, MaxFramesToReplicateChild));
	Fixture.TickFrames(10);

	/** Every machine sets the union drifting with the same push on the same server frames; then the server alone puts its union to sleep. */
	const int32 PushFrame = Safe.PickFutureServerFrame(10);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Scene.Union.Index;
	Push.Acceleration = FVector(300.0, 0.0, 0.0);
	Push.StartServerFrame = PushFrame;
	Push.EndServerFrame = PushFrame + 3;
	Recorder.AddScriptedForce(Push);
	/** A floating union at rest is asleep and a force does not wake it: every machine wakes its own as it comes to the first frame of the push. */
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Safe.At(WorldIndex, PushFrame, [this, Scene, WorldIndex]()
		{
			Fixture.GetHost().SetClusterUnionRigidState(Scene.Union, WorldIndex, ENetPhysRigidState::Dynamic);
		});
	}
	Safe.Tick(40);
	FNetPhysStateRow DriftRow;
	const double DriftSpeed = ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Union, DriftRow) ? DriftRow.LinearVelocity.X : 0.0;
	LogValue(TEXT("ServerDriftSpeed"), DriftSpeed);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), DriftSpeed >= 10.0, FString::Printf(TEXT("the server's union drifts at %.1f cm/s before it is put to sleep (10 cm/s or more expected)"), DriftSpeed)))
	{
		return;
	}
	Host.SetClusterUnionRigidState(Scene.Union, ServerWorld, ENetPhysRigidState::Sleeping);
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	Fixture.TickFrames(90);
	LogUnion(TEXT("Asleep"), Scene.Union);
	const FNetPhysClusterUnionState ServerAsleep = Host.GetClusterUnionState(Scene.Union, ServerWorld);
	const FNetPhysClusterUnionState OwnerAsleep = Host.GetClusterUnionState(Scene.Union, OwnerWorld);
	const FNetPhysClusterUnionState ObserverAsleep = Host.GetClusterUnionState(Scene.Union, ObserverWorld);
	const double OwnerErrorCm = FVector::Dist(ServerAsleep.Transform.GetLocation(), OwnerAsleep.Transform.GetLocation());
	const double ObserverErrorCm = FVector::Dist(ServerAsleep.Transform.GetLocation(), ObserverAsleep.Transform.GetLocation());
	LogValue(TEXT("OwnerErrorAfterSleepCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorAfterSleepCm"), ObserverErrorCm);
	LogValue(TEXT("OwnerResimsAfterSleep"), Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore);
	LogValue(TEXT("ObserverResimsAfterSleep"), Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore);
	Check(*ConsumerStand::MakeId(Id, TEXT("3")), ServerAsleep.RigidState == ENetPhysRigidState::Sleeping && OwnerAsleep.ReplicatedRigidState == ENetPhysRigidState::Sleeping && ObserverAsleep.ReplicatedRigidState == ENetPhysRigidState::Sleeping,
		FString::Printf(TEXT("three seconds after the server put its union to sleep the server's union is %s and the replicated rigid state says %s on the owner and %s on the observer (asleep on all three expected)"),
			ConsumerStand::GetRigidStateName(ServerAsleep.RigidState), ConsumerStand::GetRigidStateName(OwnerAsleep.ReplicatedRigidState), ConsumerStand::GetRigidStateName(ObserverAsleep.ReplicatedRigidState)));
	Check(*ConsumerStand::MakeId(Id, TEXT("4")), OwnerAsleep.RigidState == ENetPhysRigidState::Sleeping && ObserverAsleep.RigidState == ENetPhysRigidState::Sleeping,
		FString::Printf(TEXT("three seconds after the server put its union to sleep the owner's union is %s and the observer's %s (asleep on both expected)"), ConsumerStand::GetRigidStateName(OwnerAsleep.RigidState), ConsumerStand::GetRigidStateName(ObserverAsleep.RigidState)));
	if (RestRule::IsJudgedHere(Id))
	{
		const double BoundCm = ConsumerStand::GetRestBoundCm(Mode, bPrediction);
		Check(*ConsumerStand::MakeId(Id, TEXT("5")), OwnerErrorCm <= BoundCm && ObserverErrorCm <= BoundCm,
			FString::Printf(TEXT("three seconds after the server put its union to sleep the owner's union is %.2f cm from the server's and the observer's %.2f cm (at most %.0f cm expected)"), OwnerErrorCm, ObserverErrorCm, BoundCm));
	}
	HashRows(StartFrame, /*bServerRowsOnly*/ Mode != EPhysicsReplicationMode::Resimulation || !bPrediction);
}

void FNetPhysConsumerClusterSpec::RunDefaultDrift(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	/** A union that floats, in Default: on a client only replication can put it right. */
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	FUnionSceneParams Params;
	Params.Mode = EPhysicsReplicationMode::Default;
	Params.bEnableGravity = false;
	Params.FirstLocation = FVector(0.0, 0.0, 300.0);
	FUnionScene Scene;
	if (!SetUpUnionScene(Options, Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	auto MeasureErrorCm = [&Host, Scene](int32 WorldIndex)
	{
		return FVector::Dist(Host.GetClusterUnionState(Scene.Union, ServerWorld).Transform.GetLocation(), Host.GetClusterUnionState(Scene.Union, WorldIndex).Transform.GetLocation());
	};

	/** Every machine sets the union drifting with the same push on the same server frames, and wakes its own as it comes to the first of them. */
	const int32 PushFrame = Safe.PickFutureServerFrame(10);
	FNetPhysScriptedForce Push;
	Push.BodyIndex = Scene.Union.Index;
	Push.Acceleration = FVector(300.0, 0.0, 0.0);
	Push.StartServerFrame = PushFrame;
	Push.EndServerFrame = PushFrame + 3;
	Recorder.AddScriptedForce(Push);
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Safe.At(WorldIndex, PushFrame, [this, Scene, WorldIndex]()
		{
			Fixture.GetHost().SetClusterUnionRigidState(Scene.Union, WorldIndex, ENetPhysRigidState::Dynamic);
		});
	}
	Safe.Tick(40);
	FNetPhysStateRow DriftRow;
	const double DriftSpeed = ConsumerStand::FindLatestState(Recorder, ServerWorld, Scene.Union, DriftRow) ? DriftRow.LinearVelocity.X : 0.0;
	LogValue(TEXT("ServerDriftSpeed"), DriftSpeed);
	LogValue(TEXT("OwnerErrorBeforeCm"), MeasureErrorCm(OwnerWorld));
	LogValue(TEXT("ObserverErrorBeforeCm"), MeasureErrorCm(ObserverWorld));
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), DriftSpeed >= 10.0, FString::Printf(TEXT("the server's union drifts at %.1f cm/s (10 cm/s or more expected)"), DriftSpeed)))
	{
		return;
	}

	/** The owner alone has its union a metre to the side. */
	Fixture.DisplaceOnClient(Scene.Union, OwnerClient, FVector(0.0, 100.0, 0.0));
	double OwnerErrorDisplacedCm = 0.0;
	for (int32 FrameIndex = 0; FrameIndex < 5; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		OwnerErrorDisplacedCm = FMath::Max(OwnerErrorDisplacedCm, MeasureErrorCm(OwnerWorld));
	}
	LogValue(TEXT("OwnerErrorDisplacedCm"), OwnerErrorDisplacedCm);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), OwnerErrorDisplacedCm >= 50.0, FString::Printf(TEXT("within 5 engine frames of the displacement the owner's union is %.1f cm from the server's (50 cm or more expected)"), OwnerErrorDisplacedCm)))
	{
		return;
	}
	Fixture.TickFrames(90);
	LogUnion(TEXT("End"), Scene.Union);
	const ENetPhysRigidState ServerRigidState = Host.GetClusterUnionState(Scene.Union, ServerWorld).RigidState;
	const double OwnerErrorCm = MeasureErrorCm(OwnerWorld);
	const double ObserverErrorCm = MeasureErrorCm(ObserverWorld);
	LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
	LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
	Check(*ConsumerStand::MakeId(Id, TEXT("Script")), ServerRigidState == ENetPhysRigidState::Dynamic,
		FString::Printf(TEXT("three seconds after the displacement the server's union is %s (still awake and drifting expected)"), ConsumerStand::GetRigidStateName(ServerRigidState)));
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), OwnerErrorCm <= MaxDefaultDriftErrorCm && ObserverErrorCm <= MaxDefaultDriftErrorCm,
		FString::Printf(TEXT("three seconds after the owner had its drifting union a metre off, the owner's union is %.1f cm from the server's and the observer's %.1f cm (at most %.0f cm expected)"), OwnerErrorCm, ObserverErrorCm, MaxDefaultDriftErrorCm));
	HashRows(StartFrame, /*bServerRowsOnly*/ true);
}

void FNetPhysConsumerClusterSpec::RunChildren(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EPhysicsReplicationMode Mode, bool bJudgeLeaving)
{
	using namespace UE::NetPhysics::Tests;

	/** Two collections on the floor a metre apart and a union with no child at the place of the first. */
	FUnionSceneParams Params;
	Params.Mode = Mode;
	Params.bWithSecond = true;
	Params.bJoinFirst = false;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Fixture.TickFrames(30);
	Watch.Begin(Fixture);
	Fixture.TickFrames(30);
	Watch.EndStage(Fixture, TEXT("empty"));
	/** How far the owner's first simulation of a server frame had the union's particle from the server's since the stage began, logged under Tag. */
	int32 StageStartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	auto LogFirstBelief = [this, &Recorder, &StageStartFrame, Scene](const TCHAR* Tag)
	{
		const int32 LastFrame = Recorder.GetLatestServerFrame(ServerWorld, Scene.Union.Index);
		int32 NumFrames = 0;
		LogValue(*FString::Printf(TEXT("FirstBelief.%s.UnionCm"), Tag), Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Scene.Union.Index, StageStartFrame, LastFrame, ENetPhysPass::First, NumFrames));
		LogValue(*FString::Printf(TEXT("FirstBelief.%s.WitnessCm"), Tag), Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Scene.Witness.Index, StageStartFrame, LastFrame, ENetPhysPass::First, NumFrames));
		StageStartFrame = LastFrame + 1;
	};

	int32 FramesToFirst = 0;
	Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.First);
	const bool bFirstAdded = WaitForUnionChild(Scene.Union, Scene.First, /*bChild*/ true, 120, FramesToFirst);
	Fixture.TickFrames(30);
	Watch.EndStage(Fixture, TEXT("first joins"));
	LogFirstBelief(TEXT("FirstJoins"));
	LogUnion(TEXT("One"), Scene.Union);
	int32 FramesToSecond = 0;
	Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.Second);
	const bool bSecondAdded = WaitForUnionChild(Scene.Union, Scene.Second, /*bChild*/ true, 120, FramesToSecond);
	Fixture.TickFrames(30);
	Watch.EndStage(Fixture, TEXT("second joins"));
	LogFirstBelief(TEXT("SecondJoins"));
	LogUnion(TEXT("Two"), Scene.Union);
	LogValue(TEXT("FramesToFirstChild"), FramesToFirst);
	LogValue(TEXT("FramesToSecondChild"), FramesToSecond);
	const bool bJoined = bFirstAdded && bSecondAdded && FramesToFirst <= MaxFramesToReplicateChild && FramesToSecond <= MaxFramesToReplicateChild;
	if (!Check(*ConsumerStand::MakeId(Id, bJudgeLeaving ? TEXT("Joined") : TEXT("1")), bJoined,
		FString::Printf(TEXT("every world's union has the first collection as its child %d engine frames after the server added it, and the second %d frames after (at most %d each expected)"), FramesToFirst, FramesToSecond, MaxFramesToReplicateChild)))
	{
		return;
	}

	/** With both children in, every machine has each piece of each child where the server has it. */
	const FNetPhysCollectionState ServerFirst = Host.GetCollectionState(Scene.First, ServerWorld);
	const FNetPhysCollectionState ServerSecond = Host.GetCollectionState(Scene.Second, ServerWorld);
	const double OwnerPieceCm = FMath::Max(ConsumerStand::MeasurePieceError(ServerFirst, Host.GetCollectionState(Scene.First, OwnerWorld)), ConsumerStand::MeasurePieceError(ServerSecond, Host.GetCollectionState(Scene.Second, OwnerWorld)));
	const double ObserverPieceCm = FMath::Max(ConsumerStand::MeasurePieceError(ServerFirst, Host.GetCollectionState(Scene.First, ObserverWorld)), ConsumerStand::MeasurePieceError(ServerSecond, Host.GetCollectionState(Scene.Second, ObserverWorld)));
	const double OwnerUnionCm = ConsumerStand::MeasureRestError(Recorder, OwnerWorld, Scene.Union);
	const double ObserverUnionCm = ConsumerStand::MeasureRestError(Recorder, ObserverWorld, Scene.Union);
	LogValue(TEXT("OwnerPieceErrorCm"), OwnerPieceCm);
	LogValue(TEXT("ObserverPieceErrorCm"), ObserverPieceCm);
	LogValue(TEXT("OwnerUnionErrorCm"), OwnerUnionCm);
	LogValue(TEXT("ObserverUnionErrorCm"), ObserverUnionCm);
	if (!bJudgeLeaving)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("2")), FMath::Max(OwnerPieceCm, ObserverPieceCm) <= ConsumerStand::GetRestBoundCm(Mode) && OwnerUnionCm >= 0.0 && ObserverUnionCm >= 0.0 && FMath::Max(OwnerUnionCm, ObserverUnionCm) <= ConsumerStand::GetRestBoundCm(Mode),
			FString::Printf(TEXT("with both children in, the piece farthest from the server's is %.2f cm off on the owner and %.2f cm on the observer, and the union's particle %.2f cm and %.2f cm (at most %.0f cm expected)"),
				OwnerPieceCm, ObserverPieceCm, OwnerUnionCm, ObserverUnionCm, ConsumerStand::GetRestBoundCm(Mode)));
	}

	int32 FramesToRemove = 0;
	Host.RemoveClusterUnionCollection(Scene.Union, ServerWorld, Scene.First);
	const bool bRemoved = WaitForUnionChild(Scene.Union, Scene.First, /*bChild*/ false, 120, FramesToRemove);
	Fixture.TickFrames(60);
	Watch.EndStage(Fixture, TEXT("first leaves"));
	LogFirstBelief(TEXT("FirstLeaves"));
	LogValue(TEXT("FramesToRemoveChild"), FramesToRemove);
	LogUnion(TEXT("Removed"), Scene.Union);
	bool bSecondStayed = true;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		bSecondStayed &= Host.GetClusterUnionState(Scene.Union, WorldIndex).FindCollection(Scene.Second.Index) != INDEX_NONE;
	}
	if (!Check(*ConsumerStand::MakeId(Id, bJudgeLeaving ? TEXT("Left") : TEXT("3")), bRemoved && FramesToRemove <= MaxFramesToReplicateChild && bSecondStayed,
		FString::Printf(TEXT("no world's union has the first collection as its child %d engine frames after the server took it out (at most %d expected), and every world's union %s the second"), FramesToRemove, MaxFramesToReplicateChild, bSecondStayed ? TEXT("still has") : TEXT("lost"))))
	{
		return;
	}

	/** The collection that left the union is on its own again: the server alone pushes it away from the union, and the clients have to hear of that through the collection's own replication. */
	const FVector FirstBefore = ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, ServerWorld));
	const FVector OwnerFirstBefore = ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, OwnerWorld));
	const FVector ObserverFirstBefore = ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, ObserverWorld));
	Host.ApplyCollectionLinearVelocity(Scene.First, ServerWorld, INDEX_NONE, FVector(0.0, -400.0, 0.0));
	Fixture.TickFrames(120);
	Watch.EndStage(Fixture, TEXT("pushed"));
	LogFirstBelief(TEXT("Pushed"));
	LogCollection(TEXT("End"), Scene.First);
	LogUnion(TEXT("End"), Scene.Union);
	const double ServerTravelCm = FVector::Dist(FirstBefore, ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, ServerWorld)));
	const double OwnerTravelCm = FVector::Dist(OwnerFirstBefore, ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, OwnerWorld)));
	const double ObserverTravelCm = FVector::Dist(ObserverFirstBefore, ConsumerStand::GetPieceCentre(Host.GetCollectionState(Scene.First, ObserverWorld)));
	LogValue(TEXT("ServerRemovedTravelCm"), ServerTravelCm);
	LogValue(TEXT("OwnerRemovedTravelCm"), OwnerTravelCm);
	LogValue(TEXT("ObserverRemovedTravelCm"), ObserverTravelCm);
	if (bJudgeLeaving)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), ServerTravelCm >= 30.0 && OwnerTravelCm >= 0.5 * ServerTravelCm && ObserverTravelCm >= 0.5 * ServerTravelCm,
			FString::Printf(TEXT("pushed on the server alone, the collection that left the union slid %.1f cm on the server, %.1f cm on the owner and %.1f cm on the observer (30 cm or more on the server and at least half of that on each client expected: it replicates on its own again)"),
				ServerTravelCm, OwnerTravelCm, ObserverTravelCm));
		CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("2")), Watch);
	}
	else
	{
		LogStorm(Watch);
		bool bEventsRight = true;
		FString Events;
		for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
		{
			const FNetPhysClusterUnionState State = Host.GetClusterUnionState(Scene.Union, WorldIndex);
			bEventsRight &= State.NumAddedEvents == 2 && State.NumRemovedEvents == 1;
			Events += FString::Printf(TEXT("%s%s %d added and %d removed"), WorldIndex > 0 ? TEXT(", ") : TEXT(""), ConsumerStand::GetWorldName(WorldIndex), State.NumAddedEvents, State.NumRemovedEvents);
		}
		Check(*ConsumerStand::MakeId(Id, TEXT("4")), bEventsRight, FString::Printf(TEXT("the game thread was told of children joining and leaving the union: %s (2 added and 1 removed on each expected)"), *Events));
		const FNetPhysBodyId Bodies[] = { Scene.Union, Scene.Witness };
		const TCHAR* const Names[] = { TEXT("Union"), TEXT("Witness") };
		const double BoundsCm[] = { ConsumerStand::GetRestBoundCm(Mode), RestRule::RestCm };
		CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("5")), Bodies, Names, BoundsCm);
	}
	HashRows(StartFrame, Mode != EPhysicsReplicationMode::Resimulation);
}

void FNetPhysConsumerClusterSpec::RunBoxChild(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, EBoxChild Judge)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (Judge == EBoxChild::JoinsAsClusteredParticle)
	{
		/** The particle of a single body is one a cluster union can take only when the body was created with this on. */
		Options.CVars.Add({ TEXT("p.Chaos.EnableOverrideSingleParticleTypeToCluster"), TEXT("1") });
	}
	else
	{
		/** The server's union says once that it cannot take the box. */
		AddExpectedMessagePlain(TEXT("whose physics objects have no id to a cluster union"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	}
	FUnionSceneParams Params;
	Params.bJoinFirst = false;
	FUnionScene Scene;
	if (!SetUpUnionScene(Options, Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	/** The witness is a box with one simulated primitive, as a static mesh body is. */
	Host.AddClusterUnionChild(Scene.Union, ServerWorld, Scene.Witness);
	Fixture.TickFrames(60);
	LogUnion(TEXT("End"), Scene.Union);
	const FNetPhysClusterUnionState ServerState = Host.GetClusterUnionState(Scene.Union, ServerWorld);
	const bool bOnServer = ServerState.FindBody(Scene.Witness.Index) != INDEX_NONE;
	const bool bOnOwner = Host.GetClusterUnionState(Scene.Union, OwnerWorld).FindBody(Scene.Witness.Index) != INDEX_NONE;
	const bool bOnObserver = Host.GetClusterUnionState(Scene.Union, ObserverWorld).FindBody(Scene.Witness.Index) != INDEX_NONE;
	if (Judge == EBoxChild::Refused)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), !bOnServer && !bOnOwner && !bOnObserver && ServerState.NumChildComponents == 0,
			FString::Printf(TEXT("60 engine frames after the server added a simulated box to the union, the box is its child on the server: %s, on the owner: %s, on the observer: %s, and the server's union counts %d child components (no child on any and none counted expected: the union refused the box)"),
				bOnServer ? TEXT("yes") : TEXT("no"), bOnOwner ? TEXT("yes") : TEXT("no"), bOnObserver ? TEXT("yes") : TEXT("no"), ServerState.NumChildComponents));
	}
	else
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), bOnServer && bOnOwner && bOnObserver,
			FString::Printf(TEXT("60 engine frames after the server added a simulated box to the union, the box is its child on the server: %s, on the owner: %s, on the observer: %s (a child on all three expected)"),
				bOnServer ? TEXT("yes") : TEXT("no"), bOnOwner ? TEXT("yes") : TEXT("no"), bOnObserver ? TEXT("yes") : TEXT("no")));
	}
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

bool FNetPhysConsumerClusterSpec::PlayDisplacedWitness(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bWithEdit, int32& OutFramesToFirstResim, double& OutRestErrorCm, int32& OutEditFramesAfterDisplace)
{
	using namespace UE::NetPhysics::Tests;

	FUnionSceneParams Params;
	Params.bWithSecond = true;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	if (bWithEdit)
	{
		Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.Second);
	}
	Fixture.TickFrames(2);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	Fixture.DisplaceOnClient(Scene.Witness, OwnerClient, FVector(0.0, 100.0, 0.0));
	OutFramesToFirstResim = INDEX_NONE;
	OutEditFramesAfterDisplace = INDEX_NONE;
	for (int32 FrameIndex = 0; FrameIndex < 90; ++FrameIndex)
	{
		Fixture.TickFrames(1);
		if (OutEditFramesAfterDisplace == INDEX_NONE && Host.GetClusterUnionState(Scene.Union, OwnerWorld).NumChildComponents >= 2)
		{
			OutEditFramesAfterDisplace = Fixture.GetUpcomingServerFrame(OwnerWorld) - DisplaceFrame;
		}
		if (OutFramesToFirstResim == INDEX_NONE && Recorder.NumResims(OwnerWorld) > NumResimsBefore)
		{
			OutFramesToFirstResim = Fixture.GetUpcomingServerFrame(OwnerWorld) - DisplaceFrame;
		}
	}
	OutRestErrorCm = ConsumerStand::MeasureRestError(Recorder, OwnerWorld, Scene.Witness);
	return true;
}

void FNetPhysConsumerClusterSpec::RunEditDuringCorrection(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bJudgeDelay)
{
	using namespace UE::NetPhysics::Tests;

	int32 PlainFramesToResim = INDEX_NONE;
	double PlainRestErrorCm = -1.0;
	int32 Unused = INDEX_NONE;
	if (!PlayDisplacedWitness(Context, /*bWithEdit*/ false, PlainFramesToResim, PlainRestErrorCm, Unused))
	{
		return;
	}
	Fixture.TearDown();
	int32 EditFramesToResim = INDEX_NONE;
	double EditRestErrorCm = -1.0;
	int32 EditFramesAfterDisplace = INDEX_NONE;
	if (!PlayDisplacedWitness(Context, /*bWithEdit*/ true, EditFramesToResim, EditRestErrorCm, EditFramesAfterDisplace))
	{
		return;
	}
	LogValue(TEXT("Plain.FramesToFirstResim"), PlainFramesToResim);
	LogValue(TEXT("Plain.RestErrorCm"), PlainRestErrorCm);
	LogValue(TEXT("Edit.FramesToFirstResim"), EditFramesToResim);
	LogValue(TEXT("Edit.RestErrorCm"), EditRestErrorCm);
	LogValue(TEXT("Edit.EditFramesAfterDisplace"), EditFramesAfterDisplace);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), PlainFramesToResim != INDEX_NONE && EditFramesAfterDisplace != INDEX_NONE && EditFramesAfterDisplace <= PlainFramesToResim,
		FString::Printf(TEXT("without the edit the owner corrects the displaced witness by a resimulation %d frames after the displacement; with it the union's edit reaches the owner %d frames after the displacement (the edit before the correction expected)"), PlainFramesToResim, EditFramesAfterDisplace)))
	{
		return;
	}
	if (bJudgeDelay)
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), EditFramesToResim != INDEX_NONE && EditFramesToResim <= PlainFramesToResim,
			FString::Printf(TEXT("with a union edit in between the owner corrects the displaced witness by a resimulation %d frames after the displacement; without the edit %d frames after it (no later expected)"), EditFramesToResim, PlainFramesToResim));
	}
	else
	{
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), EditFramesToResim != INDEX_NONE && EditFramesToResim <= 30 && EditRestErrorCm >= 0.0 && EditRestErrorCm <= RestRule::RestCm,
			FString::Printf(TEXT("with a union edit in between the owner corrects the displaced witness by a resimulation %d frames after the displacement and has it %.2f cm from the server's at the end (within 30 frames and %.0f cm expected)"), EditFramesToResim, EditRestErrorCm, RestRule::RestCm));
	}
	RecorderHash.Add(PlainFramesToResim);
	RecorderHash.Add(EditFramesToResim);
	RecorderHash.Add(EditFramesAfterDisplace);
}

void FNetPhysConsumerClusterSpec::RunLyingAgainst(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	/** Two collections side by side on the floor, face against face; the union takes the first and the second stays on its own. Nothing moves. */
	FUnionSceneParams Params;
	Params.bWithSecond = true;
	Params.SecondLocation = FVector(0.0, 100.0, 50.0);
	Params.bJoinFirst = false;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	ConsumerStand::FStormWatch Watch;
	Watch.Begin(Fixture);
	Fixture.TickFrames(60);
	Watch.EndStage(Fixture, TEXT("both on their own"));
	Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.First);
	int32 FramesToJoin = 0;
	const bool bJoined = WaitForUnionChild(Scene.Union, Scene.First, /*bChild*/ true, 120, FramesToJoin);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Script")), bJoined, TEXT("every world's union has the first collection as its child within 120 engine frames of the server adding it")))
	{
		return;
	}
	Fixture.TickFrames(30);
	Watch.Begin(Fixture);
	const int32 RestFrame = Fixture.GetUpcomingServerFrame(ServerWorld);
	Fixture.TickFrames(90);
	Watch.EndStage(Fixture, TEXT("one in the union"));
	int32 NumFrames = 0;
	LogValue(TEXT("OwnerUnionFirstBeliefCm"), Recorder.MeasureMaxPositionError(OwnerWorld, ServerWorld, Scene.Union.Index, RestFrame, Recorder.GetLatestServerFrame(ServerWorld, Scene.Union.Index), ENetPhysPass::First, NumFrames));
	LogValue(TEXT("OwnerUnionRestErrorCm"), ConsumerStand::MeasureRestError(Recorder, OwnerWorld, Scene.Union));
	LogValue(TEXT("OwnerPieceErrorCm"), ConsumerStand::MeasurePieceError(Host.GetCollectionState(Scene.Second, ServerWorld), Host.GetCollectionState(Scene.Second, OwnerWorld)));
	LogUnion(TEXT("End"), Scene.Union);
	CheckNoStorm(ConsumerStand::MakeId(Id, TEXT("1")), Watch);
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

void FNetPhysConsumerClusterSpec::RunEventsAcrossResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bAcrossEdit)
{
	using namespace UE::NetPhysics::Tests;

	FUnionSceneParams Params;
	Params.bWithSecond = true;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The server adds the second child; the owner resimulates either well after the edit reached it, or within the frames the resimulation would replay. */
	Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.Second);
	const bool bEdited = Fixture.TickUntil([&Host, Scene]() { return Host.GetClusterUnionState(Scene.Union, OwnerWorld).NumChildComponents >= 2; }, 60);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Edit")), bEdited, TEXT("the owner's union counts the second child within 60 engine frames of the server adding it")))
	{
		return;
	}
	Fixture.TickFrames(bAcrossEdit ? 2 : 20);
	const FNetPhysClusterUnionState Before = Host.GetClusterUnionState(Scene.Union, OwnerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 RequestFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	FNetPhysResimRow Resim;
	const bool bResimRan = Safe.RunRequestedResim(Scene.Witness, OwnerClient, RequestedDepth, Resim);
	Fixture.TickFrames(30);
	const FNetPhysClusterUnionState After = Host.GetClusterUnionState(Scene.Union, OwnerWorld);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimRan"), bResimRan ? 1.0 : 0.0);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("ResimStartAfterRequestFrame"), Resim.StartServerFrame - RequestFrame);
	LogValue(TEXT("AddedEventsBefore"), Before.NumAddedEvents);
	LogValue(TEXT("AddedEventsAfter"), After.NumAddedEvents);
	LogValue(TEXT("RemovedEventsAfter"), After.NumRemovedEvents);
	LogUnion(TEXT("End"), Scene.Union);
	if (bAcrossEdit)
	{
		/** The edit blocks a rewind to its frame or before: the replay is cut to the frames after the edit, it is not dropped. */
		Check(*ConsumerStand::MakeId(Id, TEXT("1")), bResimRan && NumResims == 1 && Resim.NumSteps >= 1 && Resim.NumSteps < RequestedDepth,
			FString::Printf(TEXT("asked to replay %d frames two frames after a union edit, the owner resimulated %d times, %d steps (once, the frames after the edit only: 1 to %d steps expected)"), RequestedDepth, NumResims, Resim.NumSteps, RequestedDepth - 1));
	}
	else
	{
		if (!Check(*ConsumerStand::MakeId(Id, TEXT("Resim")), bResimRan && NumResims == 1, FString::Printf(TEXT("asked to replay %d frames twenty frames after the union edit, the owner resimulated %d times, %d steps"), RequestedDepth, NumResims, Resim.NumSteps)))
		{
			return;
		}
	}
	Check(*ConsumerStand::MakeId(Id, TEXT("2")), After.NumAddedEvents == 2 && After.NumRemovedEvents == 0 && ConsumerStand::GetChildMask(After) == ConsumerStand::GetChildMask(Before),
		FString::Printf(TEXT("the owner's game thread was told of %d children joining and %d leaving the union and its union has the children %u (2, 0 and the same %u as before the request expected: no event twice)"),
			After.NumAddedEvents, After.NumRemovedEvents, ConsumerStand::GetChildMask(After), ConsumerStand::GetChildMask(Before)));
	const FNetPhysBodyId Bodies[] = { Scene.Union, Scene.Witness };
	const TCHAR* const Names[] = { TEXT("Union"), TEXT("Witness") };
	CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("3")), Bodies, Names);
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

void FNetPhysConsumerClusterSpec::RunResimAcrossRemoval(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id)
{
	using namespace UE::NetPhysics::Tests;

	FUnionSceneParams Params;
	Params.bWithSecond = true;
	FUnionScene Scene;
	if (!SetUpUnionScene(MakeFixtureOptions(Context), Params, Scene))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	FNetPhysSafeScene Safe(Fixture);
	const int32 StartFrame = Fixture.GetUpcomingServerFrame(ServerWorld);

	/** The server adds the second child and, a second later, takes it out again. */
	Host.AddClusterUnionCollection(Scene.Union, ServerWorld, Scene.Second);
	int32 FramesToJoin = 0;
	const bool bJoined = WaitForUnionChild(Scene.Union, Scene.Second, /*bChild*/ true, 120, FramesToJoin);
	Fixture.TickFrames(30);
	const FNetPhysCollectionPhysicsState OwnerPhysicsAsChild = Host.GetCollectionPhysicsState(Scene.Second, OwnerWorld);
	Host.RemoveClusterUnionCollection(Scene.Union, ServerWorld, Scene.Second);
	const bool bLeft = bJoined && Fixture.TickUntil([&Host, Scene]() { return Host.GetClusterUnionState(Scene.Union, OwnerWorld).FindCollection(Scene.Second.Index) == INDEX_NONE; }, 60);
	if (!Check(*ConsumerStand::MakeId(Id, TEXT("Edit")), bLeft && OwnerPhysicsAsChild.bValid && OwnerPhysicsAsChild.bRootDisabled,
		FString::Printf(TEXT("the owner's union %s the second collection as its child after the server added it and %s it within 60 engine frames of the server taking it out; as a child its cluster was %s the simulation on the owner's physics thread (a child, out of the simulation, then no child expected)"),
			bJoined ? TEXT("had") : TEXT("never had"), bLeft ? TEXT("lost") : TEXT("kept"), OwnerPhysicsAsChild.bRootDisabled ? TEXT("out of") : TEXT("in"))))
	{
		return;
	}

	/** Two frames after the removal reached the owner it is asked to replay more frames than that: back into the frames in which the collection was a child. */
	Fixture.TickFrames(2);
	const FNetPhysClusterUnionState Before = Host.GetClusterUnionState(Scene.Union, OwnerWorld);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
	FNetPhysResimRow Resim;
	const bool bResimRan = Safe.RunRequestedResim(Scene.Witness, OwnerClient, RequestedDepth, Resim);
	const FNetPhysCollectionPhysicsState OwnerPhysicsAfterResim = Host.GetCollectionPhysicsState(Scene.Second, OwnerWorld);
	Fixture.TickFrames(30);
	const FNetPhysClusterUnionState After = Host.GetClusterUnionState(Scene.Union, OwnerWorld);
	const FNetPhysCollectionPhysicsState ServerPhysics = Host.GetCollectionPhysicsState(Scene.Second, ServerWorld);
	const FNetPhysCollectionPhysicsState OwnerPhysics = Host.GetCollectionPhysicsState(Scene.Second, OwnerWorld);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const double OwnerPieceCm = ConsumerStand::MeasurePieceError(Host.GetCollectionState(Scene.Second, ServerWorld), Host.GetCollectionState(Scene.Second, OwnerWorld));
	LogValue(TEXT("OwnerResims"), NumResims);
	LogValue(TEXT("ResimRan"), bResimRan ? 1.0 : 0.0);
	LogValue(TEXT("ResimSteps"), Resim.NumSteps);
	LogValue(TEXT("AddedEventsAfter"), After.NumAddedEvents);
	LogValue(TEXT("RemovedEventsAfter"), After.NumRemovedEvents);
	LogValue(TEXT("ServerPhysicsRootDisabled"), ServerPhysics.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPhysicsRootDisabledAfterResim"), OwnerPhysicsAfterResim.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPhysicsRootDisabled"), OwnerPhysics.bRootDisabled ? 1.0 : 0.0);
	LogValue(TEXT("OwnerPieceErrorCm"), OwnerPieceCm);
	LogUnion(TEXT("End"), Scene.Union);
	Check(*ConsumerStand::MakeId(Id, TEXT("1")), bResimRan && NumResims == 1 && Resim.NumSteps >= 1 && Resim.NumSteps < RequestedDepth,
		FString::Printf(TEXT("asked to replay %d frames two frames after its union lost a child, the owner resimulated %d times, %d steps (once, the frames after the removal only: 1 to %d steps expected)"), RequestedDepth, NumResims, Resim.NumSteps, RequestedDepth - 1));
	const bool bStayedOut = After.FindCollection(Scene.Second.Index) == INDEX_NONE && ConsumerStand::GetChildMask(After) == ConsumerStand::GetChildMask(Before) && After.NumAddedEvents == 2 && After.NumRemovedEvents == 1;
	const bool bOnItsOwn = ServerPhysics.bValid && !ServerPhysics.bRootDisabled && OwnerPhysicsAfterResim.bValid && !OwnerPhysicsAfterResim.bRootDisabled && OwnerPhysics.bValid && !OwnerPhysics.bRootDisabled;
	Check(*ConsumerStand::MakeId(Id, TEXT("2")), bStayedOut && bOnItsOwn && OwnerPieceCm <= RestRule::RestCm,
		FString::Printf(TEXT("after the replay the owner's union has the children %u (%u before the request), its game thread was told of %d children joining and %d leaving, and the cluster of the collection that left is %s the simulation on the server's physics thread, %s it on the owner's right after the replay and %s it a second on, its pieces %.2f cm from the server's (the same children, 2 and 1, in the simulation on its own throughout, at most %.0f cm expected)"),
			ConsumerStand::GetChildMask(After), ConsumerStand::GetChildMask(Before), After.NumAddedEvents, After.NumRemovedEvents, ServerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"),
			OwnerPhysicsAfterResim.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPhysics.bRootDisabled ? TEXT("out of") : TEXT("in"), OwnerPieceCm, RestRule::RestCm));
	const FNetPhysBodyId Bodies[] = { Scene.Union, Scene.Witness };
	const TCHAR* const Names[] = { TEXT("Union"), TEXT("Witness") };
	CheckBodiesConverged(ConsumerStand::MakeId(Id, TEXT("3")), Bodies, Names);
	HashRows(StartFrame, /*bServerRowsOnly*/ false);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
