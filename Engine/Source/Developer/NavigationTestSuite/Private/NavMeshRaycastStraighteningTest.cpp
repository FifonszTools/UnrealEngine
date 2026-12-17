// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavMeshTestWorld.h"
#include "Components/BoxComponent.h"
#include "Containers/ArrayView.h"
#include "Engine/CollisionProfile.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavLinkCustomComponent.h"
#include "NavMesh/NavMeshPath.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavigationTestingActor.h"
#include "UObject/UnrealType.h"

#if WITH_AUTOMATION_TESTS && WITH_RECAST && WITH_EDITOR

namespace UE::Navigation::RaycastStraighteningTest
{
	using NavMeshTestUtils::FNavMeshTestEnvironment;

	/** Sizes and partitions the navmesh the bent pair was placed for; the project's RecastNavMesh config would otherwise decide them. The pair
	 *  bends only under ChunkyMonotone partitioning: with the engine's default Watershed its corridor holds the straight segment. */
	constexpr float TileSizeUU = 1000.f;
	constexpr float CellSizeUU = 19.f;
	constexpr ERecastPartitioning::Type Partitioning = ERecastPartitioning::ChunkyMonotone;
	constexpr int32 ChunkSplitsPerAxis = 2;

	/** Builds the base floor and bounds with no obstacles, so the navmesh is an open field of several tiles. */
	struct FOpenFloorTestEnvironment : public FNavMeshTestEnvironment
	{
		virtual bool SpawnObstacles(FAutomationTestBase& Test) override
		{
			return true;
		}

		/** Both pairs are set because the generator swaps them: its region partitioning and chunk size come from the Layer properties and its
		 *  tile cache's from the Region ones. */
		virtual void SetNavMeshGenerationProperties() override
		{
			NavMesh->TileSizeUU = TileSizeUU;
			NavMesh->SetCellSize(ENavigationDataResolution::Default, CellSizeUU);
			NavMesh->RegionPartitioning = Partitioning;
			NavMesh->LayerPartitioning = Partitioning;
			NavMesh->RegionChunkSplits = ChunkSplitsPerAxis;
			NavMesh->LayerChunkSplits = ChunkSplitsPerAxis;
		}
	};

	/**
	 * Places a pair on the open floor whose Detour corridor leaves out the straight segment, so the string-pulled path bends at a polygon
	 * vertex on a tile edge although a navmesh raycast between the two is clear. XY only; the tests put them at the navmesh height.
	 */
	const FVector2D BentPairStart(-1700., -1700.);
	const FVector2D BentPairGoal(-500., 1500.);

	/** Centers the costly patch of the detour test on the bent pair's straight segment, with its half size and half height in UU. */
	constexpr double MidpointAlpha = 0.5;
	const FVector2D CostlyPatchCenter = FMath::Lerp(BentPairStart, BentPairGoal, MidpointAlpha);
	constexpr double CostlyPatchHalfSizeUU = 150.;
	constexpr double CostlyPatchHalfHeightUU = 40.;

	/** Counts the points of a straight path, and the fewest points a path with a bend has. */
	constexpr int32 StraightPathPointCount = 2;
	constexpr int32 MinBentPathPointCount = 3;

	/** Adds one UNavArea_Obstacle patch to the open floor, walkable but costly, across the straight segment between the bent pair. */
	struct FCostlyPatchTestEnvironment : public FOpenFloorTestEnvironment
	{
		virtual bool SpawnObstacles(FAutomationTestBase& Test) override
		{
			AActor* const PatchActor = World->SpawnActor<AActor>();
			if (PatchActor == nullptr)
			{
				Test.AddError(TEXT("Failed to spawn the costly patch actor"));
				return false;
			}

			UBoxComponent* const Patch = NewObject<UBoxComponent>(PatchActor, TEXT("CostlyPatch"));
			Patch->SetBoxExtent(FVector(CostlyPatchHalfSizeUU, CostlyPatchHalfSizeUU, CostlyPatchHalfHeightUU));
			Patch->SetWorldLocation(FVector(CostlyPatchCenter, FloorHalfExtent.Z));
			Patch->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
			Patch->bDynamicObstacle = true;
			Patch->SetAreaClassOverride(UNavArea_Obstacle::StaticClass());
			Patch->SetMobility(EComponentMobility::Static);
			PatchActor->SetRootComponent(Patch);
			Patch->RegisterComponent();
			return true;
		}
	};

	/** Sizes the wall that splits the open floor at X = 0 and the point nav link at Y = 0 that is the only way across it, in UU. */
	constexpr double LinkWallHalfThicknessUU = 20.;
	constexpr double LinkWallHalfHeightUU = 150.;
	constexpr double LinkWallOverhangUU = 100.;
	constexpr double LinkHalfSpanUU = 150.;
	constexpr double LinkHeightAboveFloorUU = 10.;

	/** Places the link test's pair on either side of the wall, offset across Y so the path bends at both link points. */
	constexpr double LinkQueryHalfSpanUU = 400.;
	constexpr double LinkQueryOffsetUU = 300.;

	/** Splits the open floor with a wall and joins the two halves with one point nav link. */
	struct FLinkedFloorTestEnvironment : public FOpenFloorTestEnvironment
	{
		/** Owned by the link actor SpawnObstacles spawns in World, so it lives until the next map load, like World itself. */
		UNavLinkCustomComponent* Link = nullptr;

		virtual bool SpawnObstacles(FAutomationTestBase& Test) override
		{
			AActor* const WallActor = World->SpawnActor<AActor>();
			if (WallActor == nullptr)
			{
				Test.AddError(TEXT("Failed to spawn the wall actor"));
				return false;
			}

			UBoxComponent* const Wall = NewObject<UBoxComponent>(WallActor, TEXT("Wall"));
			Wall->SetBoxExtent(FVector(LinkWallHalfThicknessUU, FloorHalfExtent.Y + LinkWallOverhangUU, LinkWallHalfHeightUU));
			Wall->SetWorldLocation(FVector(0., 0., FloorHalfExtent.Z + LinkWallHalfHeightUU));
			Wall->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			Wall->SetMobility(EComponentMobility::Static);
			WallActor->SetRootComponent(Wall);
			Wall->RegisterComponent();

			AActor* const LinkActor = World->SpawnActor<AActor>();
			if (LinkActor == nullptr)
			{
				Test.AddError(TEXT("Failed to spawn the link actor"));
				return false;
			}

			Link = NewObject<UNavLinkCustomComponent>(LinkActor, TEXT("Link"));
			const double LinkZ = FloorHalfExtent.Z + LinkHeightAboveFloorUU;
			Link->SetLinkData(FVector(-LinkHalfSpanUU, 0., LinkZ), FVector(LinkHalfSpanUU, 0., LinkZ), ENavLinkDirection::BothWays);
			Link->RegisterComponent();
			return true;
		}
	};

	/** Allows a path to differ from the start-to-goal distance by this fraction of it and still count as one straight line. */
	constexpr double StraightLengthTolerance = 0.01;

	/** Allows a path end to sit this far, in UU, from the point the search was given. */
	constexpr double EndpointToleranceUU = 1.;

	FVector OnNavMesh(const FNavMeshTestEnvironment& Environment, const FVector2D& Point)
	{
		return FVector(Point, Environment.NavMeshOrigin.Z);
	}

	using FNavMeshPathSharedPtr = TSharedPtr<FNavMeshPath>;

	/**
	 * Searches synchronously from Start to Goal on the environment's navmesh and returns the navmesh path, or null when the search fails;
	 * the path instance asks for raycast straightening when told to.
	 */
	FNavMeshPathSharedPtr FindPath(const FNavMeshTestEnvironment& Environment, const FVector& Start, const FVector& Goal
		, const bool bWantsRaycastStraightening)
	{
		FPathFindingQuery Query(nullptr, *Environment.NavMesh, Start, Goal);
		if (bWantsRaycastStraightening)
		{
			const FNavPathSharedPtr Instance = Environment.NavMesh->CreatePathInstance<FNavMeshPath>(Query);
			Instance->CastPath<FNavMeshPath>()->SetWantsRaycastStraightening(true);
			Query.PathInstanceToFill = Instance;
		}

		const FPathFindingResult Result = Environment.NavSys->FindPathSync(Query);
		const bool bIsNavMeshPath = Result.IsSuccessful() && Result.Path.IsValid() && Result.Path->CastPath<FNavMeshPath>() != nullptr;
		return bIsNavMeshPath ? StaticCastSharedPtr<FNavMeshPath>(Result.Path) : nullptr;
	}

	/** True when every consecutive pair of corridor polygons shares an edge, which string pulling needs to find a portal between them. */
	bool AreConsecutivePolysAdjacent(const ARecastNavMesh* const NavMesh, const TConstArrayView<NavNodeRef> Corridor)
	{
		for (int32 Index = 1; Index < Corridor.Num(); ++Index)
		{
			TArray<NavNodeRef> Neighbors;
			if (!NavMesh->GetPolyNeighbors(Corridor[Index - 1], Neighbors) || !Neighbors.Contains(Corridor[Index]))
			{
				return false;
			}
		}

		return true;
	}

	bool IsRaycastClear(const ARecastNavMesh* const NavMesh, const FVector& Start, const FVector& Goal)
	{
		FVector HitLocation;
		return !ARecastNavMesh::NavMeshRaycast(NavMesh, Start, Goal, HitLocation, nullptr);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_RemovesBend
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningRemovesBend"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_RemovesBend::RunTest(const FString& Parameters)
{
	using namespace UE::Navigation::RaycastStraighteningTest;
	FOpenFloorTestEnvironment Environment;
	if (!Environment.Setup(*this))
	{
		return false;
	}

	const FVector Start = OnNavMesh(Environment, BentPairStart);
	const FVector Goal = OnNavMesh(Environment, BentPairGoal);
	TestTrue(TEXT("The bent pair sees each other on the navmesh"), IsRaycastClear(Environment.NavMesh, Start, Goal));

	const FNavMeshPathSharedPtr BentPath = FindPath(Environment, Start, Goal, false);
	if (!TestNotNull(TEXT("Path without straightening"), BentPath.Get()))
	{
		return false;
	}

	// The pass has nothing to show when Detour's corridor already holds the straight segment; another pair is then needed here.
	TestTrue(TEXT("Detour's own path bends between the bent pair"), BentPath->GetPathPoints().Num() >= MinBentPathPointCount);

	const FNavMeshPathSharedPtr StraightPath = FindPath(Environment, Start, Goal, true);
	if (!TestNotNull(TEXT("Path with straightening"), StraightPath.Get()))
	{
		return false;
	}

	const double StartToGoal = FVector::Dist(Start, Goal);
	TestTrue(TEXT("Straightened path is string pulled"), StraightPath->IsStringPulled());
	TestEqual(TEXT("Straightened path point count"), StraightPath->GetPathPoints().Num(), StraightPathPointCount);
	TestTrue(TEXT("Straightened path starts at the start"), FVector::Dist2D(StraightPath->GetPathPoints()[0].Location, Start) < EndpointToleranceUU);
	TestTrue(TEXT("Straightened path ends at the goal"), FVector::Dist2D(StraightPath->GetPathPoints().Last().Location, Goal) < EndpointToleranceUU);
	TestTrue(TEXT("Straightened path length is the start-to-goal distance")
		, FMath::IsNearlyEqual(StraightPath->GetLength(), StartToGoal, StartToGoal * StraightLengthTolerance));
	// The default area costs its length, so the corridor costs sum to the distance only when the last ray polygon's cost is kept.
	TestTrue(TEXT("Straightened path cost is the start-to-goal distance")
		, FMath::IsNearlyEqual(StraightPath->GetCost(), StartToGoal, StartToGoal * StraightLengthTolerance));
	TestTrue(TEXT("Straightened corridor polygons share edges"), AreConsecutivePolysAdjacent(Environment.NavMesh, StraightPath->PathCorridor));
	TestEqual(TEXT("Straightened corridor has one cost per polygon"), StraightPath->PathCorridorCost.Num(), StraightPath->PathCorridor.Num());
	TestTrue(TEXT("Straightened path costs no more than Detour's"), StraightPath->GetCost() <= BentPath->GetCost() + UE_KINDA_SMALL_NUMBER);
	if (!StraightPath->PathCorridor.IsEmpty() && !BentPath->PathCorridor.IsEmpty())
	{
		TestEqual(TEXT("Straightened path keeps the start polygon"), StraightPath->PathCorridor[0], BentPath->PathCorridor[0]);
		TestEqual(TEXT("Straightened path keeps the goal polygon"), StraightPath->PathCorridor.Last(), BentPath->PathCorridor.Last());
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_OffByDefault
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningOffByDefault"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_OffByDefault::RunTest(const FString& Parameters)
{
	using namespace UE::Navigation::RaycastStraighteningTest;
	FNavMeshPath DefaultPath;
	TestFalse(TEXT("A new path does not ask for raycast straightening"), DefaultPath.WantsRaycastStraightening());

	DefaultPath.SetWantsRaycastStraightening(true);
	DefaultPath.ResetForRepath();
	TestTrue(TEXT("A repath keeps the request"), DefaultPath.WantsRaycastStraightening());

	FOpenFloorTestEnvironment Environment;
	if (!Environment.Setup(*this))
	{
		return false;
	}

	const FVector Start = OnNavMesh(Environment, BentPairStart);
	const FVector Goal = OnNavMesh(Environment, BentPairGoal);
	const FNavMeshPathSharedPtr Path = FindPath(Environment, Start, Goal, false);
	if (!TestNotNull(TEXT("Path from a search that did not ask for straightening"), Path.Get()))
	{
		return false;
	}

	TestFalse(TEXT("The search's path instance does not ask for raycast straightening"), Path->WantsRaycastStraightening());
	TestTrue(TEXT("The bend Detour finds between the bent pair stays"), Path->GetPathPoints().Num() >= MinBentPathPointCount);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_KeepsCostlyDetour
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningKeepsCostlyDetour"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_KeepsCostlyDetour::RunTest(const FString& Parameters)
{
	using namespace UE::Navigation::RaycastStraighteningTest;
	FCostlyPatchTestEnvironment Environment;
	if (!Environment.Setup(*this))
	{
		return false;
	}

	const FVector Start = OnNavMesh(Environment, BentPairStart);
	const FVector Goal = OnNavMesh(Environment, BentPairGoal);
	// The patch is walkable, so the raycast crosses it; only its cost keeps the detour.
	TestTrue(TEXT("The pair sees each other across the costly patch"), IsRaycastClear(Environment.NavMesh, Start, Goal));

	const FNavMeshPathSharedPtr BentPath = FindPath(Environment, Start, Goal, false);
	const FNavMeshPathSharedPtr Path = FindPath(Environment, Start, Goal, true);
	if (!TestNotNull(TEXT("Path without straightening around the costly patch"), BentPath.Get())
		|| !TestNotNull(TEXT("Path with straightening around the costly patch"), Path.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The path detours around the costly patch"), Path->GetPathPoints().Num() >= MinBentPathPointCount);
	// The straight segment through the patch costs more than the detour although the raycast is clear, so the pass may remove bends
	// away from the patch but never that detour, and it never leaves a costlier path or more points than the search produced.
	TestTrue(TEXT("Straightened path costs no more than Detour's around the costly patch")
		, Path->GetCost() <= BentPath->GetCost() + UE_KINDA_SMALL_NUMBER);
	TestTrue(TEXT("Straightening adds no point around the costly patch"), Path->GetPathPoints().Num() <= BentPath->GetPathPoints().Num());
	// A segment through the patch is the straight line the cost test has to refuse. The box is shrunk by two navmesh cells, so a detour
	// that hugs the rasterized edge of the area passes.
	constexpr double PatchInsetUU = 2. * CellSizeUU;
	constexpr double PatchTestHalfHeightUU = 1000.;
	const FVector PatchHalfExtent(CostlyPatchHalfSizeUU - PatchInsetUU, CostlyPatchHalfSizeUU - PatchInsetUU, PatchTestHalfHeightUU);
	const FBox PatchBox(FVector(CostlyPatchCenter, 0.) - PatchHalfExtent, FVector(CostlyPatchCenter, 0.) + PatchHalfExtent);
	const TArray<FNavPathPoint>& Points = Path->GetPathPoints();
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		const FVector& From = Points[Index - 1].Location;
		const FVector& To = Points[Index].Location;
		TestFalse(FString::Printf(TEXT("Segment %d crosses the costly patch"), Index), FMath::LineBoxIntersection(PatchBox, From, To, To - From));
	}

	TestTrue(TEXT("Detour corridor polygons share edges"), AreConsecutivePolysAdjacent(Environment.NavMesh, Path->PathCorridor));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_KeepsNavLink
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningKeepsNavLink"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_KeepsNavLink::RunTest(const FString& Parameters)
{
	using namespace UE::Navigation::RaycastStraighteningTest;
	FLinkedFloorTestEnvironment Environment;
	if (!Environment.Setup(*this))
	{
		return false;
	}

	const FVector Start = OnNavMesh(Environment, FVector2D(-LinkQueryHalfSpanUU, LinkQueryOffsetUU));
	const FVector Goal = OnNavMesh(Environment, FVector2D(LinkQueryHalfSpanUU, -LinkQueryOffsetUU));
	const FNavMeshPathSharedPtr BentPath = FindPath(Environment, Start, Goal, false);
	const FNavMeshPathSharedPtr StraightPath = FindPath(Environment, Start, Goal, true);
	if (!TestNotNull(TEXT("Path without straightening across the link"), BentPath.Get())
		|| !TestNotNull(TEXT("Path with straightening across the link"), StraightPath.Get()))
	{
		return false;
	}

	TestFalse(TEXT("The path across the wall is complete"), StraightPath->IsPartial());
	TestTrue(TEXT("The path across the wall uses the link"), StraightPath->ContainsCustomLink(Environment.Link->GetId()));
	TestTrue(TEXT("The path bends at the link's points"), BentPath->GetPathPoints().Num() >= MinBentPathPointCount);
	// Both points of the link end or start a link segment, which the pass never removes, so the path stays as the search left it.
	TestTrue(TEXT("Straightening keeps the search's corridor across the link"), StraightPath->PathCorridor == BentPath->PathCorridor);
	TestEqual(TEXT("Straightening keeps the search's point count across the link"), StraightPath->GetPathPoints().Num()
		, BentPath->GetPathPoints().Num());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_ReplaceCorridorRange
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningReplaceCorridorRange"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_ReplaceCorridorRange::RunTest(const FString& Parameters)
{
	// The splice reads no navmesh, so any poly refs serve, and edges set by hand stand in for generated ones.
	FNavMeshPath Path;
	Path.PathCorridor = { 1, 2, 3 };
	Path.PathCorridorCost = { 0., 10., 20. };
	Path.SetPathCorridorEdges({ FNavigationPortalEdge(), FNavigationPortalEdge() });

	AddExpectedError(TEXT("ReplaceCorridorRange: first index 2, count 2 outside a corridor of 3 polys"), EAutomationExpectedErrorFlags::Contains, 1);
	Path.ReplaceCorridorRange(2, 2, {}, {});
	TestTrue(TEXT("A range past the corridor's end leaves the corridor unchanged"), Path.PathCorridor == TArray<NavNodeRef>({ 1, 2, 3 }));
	TestEqual(TEXT("A range past the corridor's end keeps the cached edges"), Path.GetPathCorridorEdges().Num(), 2);

	AddExpectedError(TEXT("ReplaceCorridorRange: first index 2147483647, count 1 outside a corridor of 3 polys")
		, EAutomationExpectedErrorFlags::Contains, 1);
	Path.ReplaceCorridorRange(MAX_int32, 1, {}, {});
	TestTrue(TEXT("A first index at the integer limit leaves the corridor unchanged"), Path.PathCorridor == TArray<NavNodeRef>({ 1, 2, 3 }));

	const NavNodeRef TwoPolys[] = { 4, 5 };
	const FVector::FReal OneCost[] = { 5. };
	AddExpectedError(TEXT("ReplaceCorridorRange: 1 costs for 2 polys"), EAutomationExpectedErrorFlags::Contains, 1);
	Path.ReplaceCorridorRange(1, 1, TwoPolys, OneCost);
	TestTrue(TEXT("A cost count unlike the poly count leaves the corridor unchanged"), Path.PathCorridor == TArray<NavNodeRef>({ 1, 2, 3 }));

	const FVector::FReal TwoCosts[] = { 5., 6. };
	Path.ReplaceCorridorRange(1, 1, TwoPolys, TwoCosts);
	TestTrue(TEXT("Two polys replace the middle one"), Path.PathCorridor == TArray<NavNodeRef>({ 1, 4, 5, 3 }));
	TestTrue(TEXT("Their costs replace the middle cost"), Path.PathCorridorCost == TArray<FVector::FReal>({ 0., 5., 6., 20. }));
	// No navigation data is set, so the accessor cannot regenerate and returns what the splice left behind.
	TestTrue(TEXT("A splice drops the cached edges"), Path.GetPathCorridorEdges().IsEmpty());

	Path.ReplaceCorridorRange(0, Path.PathCorridor.Num(), {}, {});
	TestTrue(TEXT("Replacing the whole corridor with nothing empties it"), Path.PathCorridor.IsEmpty());
	TestTrue(TEXT("An empty corridor reports no edges"), Path.GetPathCorridorEdges().IsEmpty());
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNavMeshRaycastStraightening_TestingActor
	, "System.Navigation.NavMesh.Pathfinding.RaycastStraighteningTestingActor"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNavMeshRaycastStraightening_TestingActor::RunTest(const FString& Parameters)
{
	using namespace UE::Navigation::RaycastStraighteningTest;
	FOpenFloorTestEnvironment Environment;
	if (!Environment.Setup(*this))
	{
		return false;
	}

	// World owns the actors, like the obstacles the environments spawn.
	ANavigationTestingActor* const StartActor = Environment.World->SpawnActor<ANavigationTestingActor>(OnNavMesh(Environment, BentPairStart)
		, FRotator::ZeroRotator);
	ANavigationTestingActor* const GoalActor = Environment.World->SpawnActor<ANavigationTestingActor>(OnNavMesh(Environment, BentPairGoal)
		, FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("Start actor"), StartActor) || !TestNotNull(TEXT("Goal actor"), GoalActor))
	{
		return false;
	}

	StartActor->OtherActor = GoalActor;
	GoalActor->OtherActor = StartActor;
	StartActor->bSearchStart = true;
	GoalActor->bSearchStart = false;
	// The step-by-step debug search is not under test.
	StartActor->bGatherDetailedInfo = false;
	StartActor->UpdatePathfinding();
	if (!TestTrue(TEXT("The start actor finds a path"), StartActor->bPathExist && StartActor->LastPath.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("The actor's own search bends between the bent pair"), StartActor->LastPath->GetPathPoints().Num() >= MinBentPathPointCount);

	// Ticking the checkbox in the details panel ends in this call, which re-runs the search for every Pathfinding property.
	StartActor->bUseRaycastStraightening = true;
	FProperty* const ToggledProperty = FindFProperty<FProperty>(ANavigationTestingActor::StaticClass()
		, GET_MEMBER_NAME_CHECKED(ANavigationTestingActor, bUseRaycastStraightening));
	FPropertyChangedEvent ToggleEvent(ToggledProperty);
	StartActor->PostEditChangeProperty(ToggleEvent);
	if (!TestTrue(TEXT("The toggled actor finds a path"), StartActor->bPathExist && StartActor->LastPath.IsValid()))
	{
		return false;
	}

	const double StartToGoal = FVector::Dist(StartActor->GetActorLocation(), GoalActor->GetActorLocation());
	TestEqual(TEXT("The toggled actor's path point count"), StartActor->LastPath->GetPathPoints().Num(), StraightPathPointCount);
	TestTrue(TEXT("The toggled actor's path cost is the start-to-goal distance")
		, FMath::IsNearlyEqual(StartActor->LastPath->GetCost(), StartToGoal, StartToGoal * StraightLengthTolerance));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS && WITH_RECAST && WITH_EDITOR
