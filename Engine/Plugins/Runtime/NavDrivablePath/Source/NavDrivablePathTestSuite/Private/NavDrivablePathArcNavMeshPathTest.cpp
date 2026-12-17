// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS && WITH_RECAST && WITH_EDITOR

#include "AI/Navigation/NavigationTypes.h"
#include "AI/Navigation/NavQueryFilter.h"
#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "Math/NumericLimits.h"
#include "NavDrivablePathArcNavMeshPath.h"
#include "NavDrivablePathTestingActor.h"
#include "NavDrivablePathTestGrid.h"
#include "NavDrivablePathTestRecastPath.h"
#include "NavDrivablePathTestRecastWorld.h"
#include "NavDrivablePathTestsCommon.h"
#include "NavDrivablePathTypes.h"
#include "NavigationSystem.h"
#include "NavigationSystemTypes.h"
#include "NavMesh/RecastNavMesh.h"

namespace UE::NavDrivablePath::Test
{
	namespace
	{
		/** World size of one grid cell; the maps' turning radius of six cells becomes 600 units. */
		constexpr double WorldUnitsPerCell = 100.;

		/** Scales a preset map to world units through its grid's CellSize. */
		FTestMap MakeWorldMap(FTestMap Map)
		{
			Map.Grid.CellSize = WorldUnitsPerCell;
			return Map;
		}

		FNavDrivablePathPlanParams MakeWorldParams()
		{
			FNavDrivablePathPlanParams Params;
			Params.MinTurnRadius = Maps::TurnRadiusInCells * static_cast<float>(WorldUnitsPerCell);
			Params.PlanTimeWarningSeconds = NoPlanTimeWarningSeconds;
			return Params;
		}

		/** Runs the shared search between the map's start and goal states in world units. */
		FArcNavMeshPathSharedPtr FindMapArcPath(const FTestRecastWorld& World, const FNavDrivablePathPlanParams& Params
			, FPathFindingResult& OutResult)
		{
			const FDirectedLocation Start = World.ToWorldDirectedLocation(World.GetMap().Start);
			const FDirectedLocation Goal = World.ToWorldDirectedLocation(World.GetMap().Goal);
			return FindUnplannedArcPath(World.NavMesh, Start, Goal, Params, OutResult);
		}

		bool AreAllNodeRefsIn(const TArray<FNavPathPoint>& Points, const TConstArrayView<NavNodeRef> Polys)
		{
			for (const FNavPathPoint& Point : Points)
			{
				if (!Polys.Contains(Point.NodeRef))
				{
					return false;
				}
			}

			return true;
		}

		bool AreAllIn(const TConstArrayView<NavNodeRef> Items, const TConstArrayView<NavNodeRef> Set)
		{
			for (const NavNodeRef Item : Items)
			{
				if (!Set.Contains(Item))
				{
					return false;
				}
			}

			return true;
		}

		/**
		 * Spawns a search-start testing actor at the map's start state, paired with a goal actor at its goal state, with the world's plan
		 * parameters; returns the start actor, null when either failed to spawn. Spawned into the test world, which keeps them like the
		 * floor and the obstacles. No search has run.
		 */
		/** True when Point lies more than Margin inside every edge of the convex polygon Vertices outlines, seen from above, at any winding. */
		bool IsInsideConvexPoly2D(const TConstArrayView<FVector> Vertices, const FVector2D& Point, const double Margin)
		{
			int32 Sign = 0;
			for (int32 Index = 0; Index < Vertices.Num(); ++Index)
			{
				const FVector2D From(Vertices[Index]);
				const FVector2D Edge = FVector2D(Vertices[(Index + 1) % Vertices.Num()]) - From;
				const double Length = Edge.Size();
				if (Length <= UE_DOUBLE_SMALL_NUMBER)
				{
					continue;
				}

				const double Distance = FVector2D::CrossProduct(Edge, Point - From) / Length;
				const int32 DistanceSign = Distance > Margin ? 1 : Distance < -Margin ? -1 : 0;
				if (DistanceSign == 0 || (Sign != 0 && DistanceSign != Sign))
				{
					return false;
				}

				Sign = DistanceSign;
			}

			return Sign != 0;
		}

		/**
		 * Counts the segments whose midpoint lies more than Margin inside one of CandidatePolys and names that polygon at the segment's
		 * start point; INDEX_NONE when such a start point names another polygon. A midpoint inside none is skipped: a chord that left the
		 * free space, or one within the containment tolerance of an edge, which the lift leaves with the polygon it tests first. The first
		 * segment is skipped too: the engine's start point keeps Detour's polygon.
		 */
		int32 CountSegmentsNamingTheirPoly(const ARecastNavMesh* NavMesh, const TConstArrayView<NavNodeRef> CandidatePolys
			, const TArray<FNavPathPoint>& Points, const double Margin)
		{
			int32 NumChecked = 0;
			TArray<FVector> Vertices;
			for (int32 Index = 1; Index + 1 < Points.Num(); ++Index)
			{
				const FVector2D Midpoint = FVector2D(Points[Index].Location + Points[Index + 1].Location) * 0.5;
				for (const NavNodeRef PolyRef : CandidatePolys)
				{
					if (NavMesh->GetPolyVerts(PolyRef, Vertices) && IsInsideConvexPoly2D(Vertices, Midpoint, Margin))
					{
						if (PolyRef != Points[Index].NodeRef)
						{
							return INDEX_NONE;
						}

						++NumChecked;
						break;
					}
				}
			}

			return NumChecked;
		}

		ANavDrivablePathTestingActor* SpawnTestingActorPair(const FTestRecastWorld& World)
		{
			const FDirectedLocation Start = World.ToWorldDirectedLocation(World.GetMap().Start);
			const FDirectedLocation Goal = World.ToWorldDirectedLocation(World.GetMap().Goal);
			ANavDrivablePathTestingActor* const StartActor = World.World->SpawnActor<ANavDrivablePathTestingActor>(Start.Location
				, Start.Direction.Rotation());
			ANavDrivablePathTestingActor* const GoalActor = World.World->SpawnActor<ANavDrivablePathTestingActor>(Goal.Location
				, Goal.Direction.Rotation());
			if (StartActor == nullptr || GoalActor == nullptr)
			{
				return nullptr;
			}

			StartActor->OtherActor = GoalActor;
			GoalActor->OtherActor = StartActor;
			StartActor->bSearchStart = true;
			GoalActor->bSearchStart = false;
			StartActor->bGatherDetailedInfo = false;
			StartActor->PlanParams = MakeWorldParams();
			return StartActor;
		}
	}

	struct FNavDrivablePathTest_PathFillsCreatedInstance : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, MakeWorldParams(), Result);
			AITEST_NOT_NULL("CreateForQuery returns the path", Path.Get());
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			AITEST_TRUE("the engine filled the created instance", Result.Path.Get() == Path.Get());
			AITEST_NOT_NULL("the result casts to the arc path type", Result.Path->CastPath<FArcNavMeshPath>());
			AITEST_TRUE("the path is string pulled", Path->IsStringPulled());
			AITEST_TRUE("a fresh path has a plan pending", Path->IsArcPlanPending());
			AITEST_FALSE("a fresh path has no arc path", Path->HasArcPath());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathFillsCreatedInstance
		, "System.AI.NavDrivablePath.Path.FillsCreatedInstance"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** The open room's start faces away from its goal, so the arc path turns around before the straight. */
	struct FNavDrivablePathTest_PathPlansOnOpenFloor : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, MakeWorldParams(), Result);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			const TArray<FNavPathPoint> StringPulled = Path->GetPathPoints();

			AITEST_TRUE("the arc path plans", Path->PlanArcPath());
			AITEST_TRUE("the path has an arc path", Path->HasArcPath());
			AITEST_FALSE("no plan is pending", Path->IsArcPlanPending());
			AITEST_TRUE("the first corridor planned", Path->HasArcPath() && Path->GetPlanResult().Stats.NumRetries == 0);
			const TArray<FNavPathPoint>& Points = Path->GetPathPoints();
			AITEST_TRUE("the tessellation has more points than the string-pulled path", Points.Num() > StringPulled.Num());
			AITEST_EQUAL("one primitive index per point", Path->GetPrimitiveIndexPerPathPoint().Num(), Points.Num());
			AITEST_TRUE("the start keeps its location", Points[0].Location.Equals(StringPulled[0].Location));
			AITEST_TRUE("the goal keeps its location", Points.Last().Location.Equals(StringPulled.Last().Location));
			AITEST_TRUE("every point lies on the navmesh", AreAllPointsOnNavMesh(World.NavMesh, Points, Path->GetFilter()));
			AITEST_TRUE("every point names a free-space polygon", AreAllNodeRefsIn(Points, Path->GetPlanResult().FreeSpacePolys));
			// Detour names the polygon entered at a point, which a path follower reads for the segment that starts there.
			const double InsideMargin = 2. * MakeWorldParams().ContainmentTolerance;
			// Every polygon a point can lie in is a free-space polygon, so a segment in one no point names is checked too.
			const int32 NumSegmentsNamingTheirPoly = CountSegmentsNamingTheirPoly(World.NavMesh, Path->GetPlanResult().FreeSpacePolys, Points
				, InsideMargin);
			AITEST_TRUE("every point names the polygon of the segment it starts", NumSegmentsNamingTheirPoly != INDEX_NONE);
			AITEST_TRUE("the path crosses between polygons", NumSegmentsNamingTheirPoly > 0 && Path->PathCorridor.Num() > 1);
			AITEST_TRUE("consecutive corridor polygons share an edge", AreConsecutivePolysAdjacent(World.NavMesh, Path->PathCorridor));
			AITEST_TRUE("the corridor starts at the engine's first polygon", Path->PathCorridor[0] == StringPulled[0].NodeRef);
			AITEST_TRUE("the corridor ends at the engine's last polygon", Path->PathCorridor.Last() == StringPulled.Last().NodeRef);
			AITEST_TRUE("the path contains the polygon under its middle point", Path->ContainsNode(Points[Points.Num() / 2].NodeRef));
			AITEST_TRUE("a planned path reports no cost", Path->GetCost() == 0.);
			AITEST_TRUE("the arc path turns", Path->GetPlanResult().ArcPath.Primitives.Num() > 1);

			const int32 NumPoints = Points.Num();
			AITEST_TRUE("a second call plans nothing and succeeds", Path->PlanArcPath());
			AITEST_EQUAL("the points are unchanged by the second call", Path->GetPathPoints().Num(), NumPoints);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathPlansOnOpenFloor
		, "System.AI.NavDrivablePath.Path.PlansOnOpenFloor"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	struct FNavDrivablePathTest_PathFindsAndPlansInOneCall : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			UNavigationSystemV1* const NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World.NavMesh->GetWorld());
			AITEST_NOT_NULL("the world has a navigation system", NavSys);
			const FDirectedLocation Start = World.ToWorldDirectedLocation(World.GetMap().Start);
			const FDirectedLocation Goal = World.ToWorldDirectedLocation(World.GetMap().Goal);
			const FPathFindingQuery Query(nullptr, *World.NavMesh, Start.Location, Goal.Location);
			const FPathFindingResult Result = FArcNavMeshPath::FindArcPathSync(NavSys, Query, MakeWorldParams(), Start.Direction, Goal.Direction);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			const FArcNavMeshPath* const Path = Result.Path->CastPath<FArcNavMeshPath>();
			AITEST_NOT_NULL("the result is an arc path", Path);
			AITEST_TRUE("the one call planned the arcs", Path->HasArcPath());
			AITEST_TRUE("every point lies on the navmesh", AreAllPointsOnNavMesh(World.NavMesh, Path->GetPathPoints()));

			FPathFindingQuery NoNavDataQuery = Query;
			NoNavDataQuery.NavData.Reset();
			const FPathFindingResult NoNavDataResult = FArcNavMeshPath::FindArcPathSync(NavSys, NoNavDataQuery, MakeWorldParams(), Start.Direction
				, Goal.Direction);
			AITEST_FALSE("a query without navigation data fails", NoNavDataResult.IsSuccessful());
			AITEST_FALSE("a query without navigation data makes no path", NoNavDataResult.Path.IsValid());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathFindsAndPlansInOneCall
		, "System.AI.NavDrivablePath.Path.FindsAndPlansInOneCall"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	struct FNavDrivablePathTest_PathFailsWhenNoArcFits : FAITestBase
	{
		/** A radius this many times the room's width fits no arc. */
		static constexpr double RadiusInRoomWidths = 10.;

		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FNavDrivablePathPlanParams Params = MakeWorldParams();
			Params.MinTurnRadius = static_cast<float>(RadiusInRoomWidths * World.GetMap().Grid.NumColumns * WorldUnitsPerCell);
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, Params, Result);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			const TArray<FNavPathPoint> StringPulled = Path->GetPathPoints();

			AITEST_FALSE("the arc path does not plan", Path->PlanArcPath());
			AITEST_FALSE("the path has no arc path", Path->HasArcPath());
			AITEST_FALSE("no plan is pending after the failure", Path->IsArcPlanPending());
			AITEST_EQUAL("the string-pulled points stay", Path->GetPathPoints().Num(), StringPulled.Num());
			for (int32 Index = 0; Index < StringPulled.Num(); ++Index)
			{
				AITEST_TRUE("a string-pulled point stays in place", Path->GetPathPoints()[Index].Location.Equals(StringPulled[Index].Location));
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathFailsWhenNoArcFits
		, "System.AI.NavDrivablePath.Path.FailsWhenNoArcFits"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** The hairpin trap's shortest corridor turns back on itself inside the radius; the retry takes the wide detour. */
	struct FNavDrivablePathTest_PathRetriesThroughTheHairpin : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeHairpinTrap()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, MakeWorldParams(), Result);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			const TArray<NavNodeRef> FirstCorridor = Path->PathCorridor;

			FPlanDebugGeometry Debug;
			AITEST_TRUE("the arc path plans", Path->PlanArcPath(&Debug));
			AITEST_TRUE("a retry planned", Path->GetPlanResult().Stats.NumRetries >= 1);
			// A side's casts slip past a wall cut short at a tile border here; the band keeps the wall the other side traced, so it plans the
			// retry inside the polygons.
			AITEST_TRUE("the band planned the retry", IsBandStage(Path->GetPlanResult().Stats.Stage));
			AITEST_EQUAL("band chains the polygons rejected", Path->GetPlanResult().Stats.NumRejectedBandChains, 0);
			AITEST_TRUE("the first corridor was rejected", Debug.RejectedCorridors.Num() >= 1);
			AITEST_TRUE("the rejected corridor is the engine's first", Debug.RejectedCorridors[0] == FirstCorridor);
			const TArray<NavNodeRef>& Retried = Path->GetPlanResult().PathCorridor;
			AITEST_TRUE("the path's corridor starts where the retried one does", Path->PathCorridor[0] == Retried[0]);
			AITEST_TRUE("the path's corridor ends where the retried one does", Path->PathCorridor.Last() == Retried.Last());
			AITEST_TRUE("the path's corridor lies in the retry's free space", AreAllIn(Path->PathCorridor, Path->GetPlanResult().FreeSpacePolys));
			AITEST_TRUE("consecutive corridor polygons share an edge", AreConsecutivePolysAdjacent(World.NavMesh, Path->PathCorridor));
			AITEST_TRUE("every point lies on the navmesh", AreAllPointsOnNavMesh(World.NavMesh, Path->GetPathPoints()));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathRetriesThroughTheHairpin
		, "System.AI.NavDrivablePath.Path.RetriesThroughTheHairpin"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** One call's solve and time budgets cover its corridor retries: once either is spent, the hairpin's detour is never searched. */
	struct FNavDrivablePathTest_PathCallBudgetsEndTheCorridorRetries : FAITestBase
	{
		/** A call time far below what the first corridor's attempts take, in milliseconds. */
		static constexpr float TinyPlanMilliseconds = 1.e-6f;

		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeHairpinTrap()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			// Searches and plans the hairpin's path with Params; bOutSearched is false when the corridor search itself failed.
			const auto PlanHairpin = [&World](const FNavDrivablePathPlanParams& Params, bool& bOutSearched, FPlanResult& OutResult, FPlanDebugGeometry& OutDebug)
			{
				FPathFindingResult Result;
				const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, Params, Result);
				bOutSearched = Result.IsSuccessful() && Path.IsValid();
				const bool bPlanned = bOutSearched && Path->PlanArcPath(&OutDebug);
				OutResult = bOutSearched ? Path->GetPlanResult() : FPlanResult();
				return bPlanned;
			};

			bool bSearched = false;
			FPlanResult Free;
			FPlanDebugGeometry FreeDebug;
			AITEST_TRUE("unbudgeted, the hairpin plans", PlanHairpin(MakeWorldParams(), bSearched, Free, FreeDebug));
			AITEST_TRUE("... on a retried corridor", Free.Stats.NumRetries >= 1);

			FNavDrivablePathPlanParams FirstOnly = MakeWorldParams();
			FirstOnly.MaxRetries = 0;
			FPlanResult First;
			FPlanDebugGeometry FirstDebug;
			AITEST_FALSE("the first corridor alone does not plan", PlanHairpin(FirstOnly, bSearched, First, FirstDebug));
			AITEST_TRUE("... the search having found it", bSearched);
			const int32 FirstSolves = First.Stats.NumFailedAttemptSolves;
			AITEST_INFO(FString::Printf(TEXT("the first corridor's attempts spend %d solves, the planned call %d"), FirstSolves, Free.Stats.NumPlanSolves()));
			AITEST_TRUE("... its attempts spending solves", FirstSolves >= 1);

			// A budget the first corridor spends: no retry runs.
			FNavDrivablePathPlanParams Budgeted = MakeWorldParams();
			Budgeted.MaxPlanSolves = FirstSolves;
			FPlanResult BudgetedResult;
			FPlanDebugGeometry BudgetedDebug;
			AITEST_FALSE("a budget the first corridor spends: no plan", PlanHairpin(Budgeted, bSearched, BudgetedResult, BudgetedDebug));
			AITEST_TRUE("... no retry searched", BudgetedResult.Stats.NumRetries == 0 && BudgetedDebug.RejectedCorridors.Num() == 1);
			Budgeted.MaxPlanSolves = Free.Stats.NumPlanSolves() + 1;
			AITEST_TRUE("a budget above the planned call's solves plans as unbudgeted", PlanHairpin(Budgeted, bSearched, BudgetedResult, BudgetedDebug)
				&& BudgetedResult.Stats.NumRetries == Free.Stats.NumRetries && BudgetedResult.Stats.Stage == Free.Stats.Stage);

			// A call time below a solve's, with no floor of solves: the first corridor's attempts end it, and no retry runs.
			FNavDrivablePathPlanParams Timed = MakeWorldParams();
			Timed.MaxPlanMilliseconds = TinyPlanMilliseconds;
			FPlanResult TimedResult;
			FPlanDebugGeometry TimedDebug;
			AITEST_FALSE("a call time below a solve's: no plan", PlanHairpin(Timed, bSearched, TimedResult, TimedDebug));
			AITEST_TRUE("... its time spent", TimedResult.Stats.bPlanTimeSpent);
			AITEST_TRUE("... no retry searched", TimedResult.Stats.NumRetries == 0 && TimedDebug.RejectedCorridors.Num() == 1);
			// A floor above the planned call's solves never looks at the clock, so the call plans as unbudgeted.
			Timed.PlanTimeMinSolves = Free.Stats.NumPlanSolves() + 1;
			AITEST_TRUE("a floor above the call's solves plans as unbudgeted", PlanHairpin(Timed, bSearched, TimedResult, TimedDebug)
				&& TimedResult.Stats.NumRetries == Free.Stats.NumRetries && !TimedResult.Stats.bPlanTimeSpent);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathCallBudgetsEndTheCorridorRetries
		, "System.AI.NavDrivablePath.Path.CallBudgetsEndTheCorridorRetries"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** A second search on the same instance, as a repath runs one, refills the string-pulled points and leaves the plan pending. */
	struct FNavDrivablePathTest_PathRepathLeavesThePlanPending : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, MakeWorldParams(), Result);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			AITEST_TRUE("the arc path plans", Path->PlanArcPath());
			const int32 NumPlannedPoints = Path->GetPathPoints().Num();

			FPathFindingQuery Repath(nullptr, *World.NavMesh, Path->GetStartLocation(), Path->GetEndLocation());
			Repath.SetPathInstanceToUpdate(Path);
			const FPathFindingResult RepathResult = World.NavSys->FindPathSync(Repath);
			AITEST_TRUE("the repath succeeds", RepathResult.IsSuccessful());
			AITEST_TRUE("the repath filled the same instance", RepathResult.Path.Get() == Path.Get());
			AITEST_TRUE("the refilled path has a plan pending", Path->IsArcPlanPending());
			AITEST_FALSE("the refilled path has no arc path", Path->HasArcPath());
			AITEST_TRUE("the refilled path is string pulled again", Path->GetPathPoints().Num() < NumPlannedPoints);
			AITEST_TRUE("the refilled path plans again", Path->PlanArcPath());
			AITEST_EQUAL("the second plan has the same points", Path->GetPathPoints().Num(), NumPlannedPoints);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathRepathLeavesThePlanPending
		, "System.AI.NavDrivablePath.Path.RepathLeavesThePlanPending"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** A repath keeps the directions the path was created with; the owner sets the agent's new heading before planning again. */
	struct FNavDrivablePathTest_PathRepathPlansWithNewStartDirection : FAITestBase
	{
		/** The first chord of a plan follows the start direction within the tessellation angle; a quarter turn away would give 0. */
		static constexpr double MinFirstChordDot = 0.7;

		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			FPathFindingResult Result;
			const FArcNavMeshPathSharedPtr Path = FindMapArcPath(World, MakeWorldParams(), Result);
			AITEST_TRUE("the search succeeds", Result.IsSuccessful());
			AITEST_TRUE("the arc path plans", Path->PlanArcPath());
			const FVector FirstStartDirection = Path->GetStartDirection();

			FPathFindingQuery Repath(nullptr, *World.NavMesh, Path->GetStartLocation(), Path->GetEndLocation());
			Repath.SetPathInstanceToUpdate(Path);
			AITEST_TRUE("the repath succeeds", World.NavSys->FindPathSync(Repath).IsSuccessful());
			AITEST_TRUE("the repath keeps the start direction", Path->GetStartDirection().Equals(FirstStartDirection));

			// A quarter turn to the left, which the open room fits.
			const FVector TurnedStartDirection(-FirstStartDirection.Y, FirstStartDirection.X, 0.);
			Path->SetStartDirection(TurnedStartDirection);
			AITEST_TRUE("the refilled path plans again", Path->PlanArcPath());
			AITEST_TRUE("the path reports the new start direction", Path->GetStartDirection().Equals(TurnedStartDirection));
			const TArray<FNavPathPoint>& Points = Path->GetPathPoints();
			AITEST_TRUE("the plan has a first chord", Points.Num() >= 2);
			const FVector FirstChord = (Points[1].Location - Points[0].Location).GetSafeNormal2D();
			AITEST_TRUE("the plan leaves in the new direction", FVector::DotProduct(FirstChord, TurnedStartDirection) > MinFirstChordDot);
			AITEST_TRUE("every point lies on the navmesh", AreAllPointsOnNavMesh(World.NavMesh, Points));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_PathRepathPlansWithNewStartDirection
		, "System.AI.NavDrivablePath.Path.RepathPlansWithNewStartDirection"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** A repath the navigation system runs in place leaves the arc plan pending; the testing actor's tick plans it again. */
	struct FNavDrivablePathTest_TestingActorReplansAfterInPlaceRepath : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the start actor finds a path", StartActor->bPathExist && StartActor->LastPath.IsValid());
			AITEST_TRUE("the start actor plans an arc path", StartActor->bHasArcPath);
			const FArcNavMeshPath* const Path = StartActor->LastPath->CastPath<FArcNavMeshPath>();
			AITEST_NOT_NULL("the actor's path is an arc path", Path);
			const int32 NumPlannedPoints = Path->GetPathPoints().Num();

			FPathFindingQuery Repath(nullptr, *World.NavMesh, Path->GetStartLocation(), Path->GetEndLocation());
			Repath.SetPathInstanceToUpdate(StartActor->LastPath);
			AITEST_TRUE("the repath succeeds", World.NavSys->FindPathSync(Repath).IsSuccessful());
			AITEST_TRUE("the repath leaves the plan pending", Path->IsArcPlanPending());
			// Cleared here because the search set them already, so the event's refresh shows. The navigation data fires the event once it
			// refilled the path; the base actor observes it.
			StartActor->bPathExist = false;
			StartActor->PathCost = 0.;
			StartActor->LastPath->DoneUpdating(ENavPathUpdateType::NavigationChanged);
			AITEST_TRUE("the update event refreshes the path status", StartActor->bPathExist && !StartActor->bPathIsPartial);
			AITEST_TRUE("the update event refreshes the cost to the string-pulled path's", StartActor->PathCost > 0.);
			AITEST_FALSE("the update event leaves no plan pending", Path->IsArcPlanPending());
			AITEST_TRUE("the update event plans the arc path again", StartActor->bHasArcPath);
			AITEST_EQUAL("the second plan has the same points", Path->GetPathPoints().Num(), NumPlannedPoints);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorReplansAfterInPlaceRepath
		, "System.AI.NavDrivablePath.Path.TestingActorReplansAfterInPlaceRepath"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** The path keeps the headings its query was built with through a repath; the testing actor's plan takes the actors' current ones. */
	struct FNavDrivablePathTest_TestingActorRepathPlansWithTurnedActors : FAITestBase
	{
		/** An end chord follows its heading within the tessellation angle; a quarter turn away would give 0. */
		static constexpr double MinChordDot = 0.7;

		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the start actor plans an arc path", StartActor->bHasArcPath && StartActor->LastPath.IsValid());
			const FArcNavMeshPath* const Path = StartActor->LastPath->CastPath<FArcNavMeshPath>();
			AITEST_NOT_NULL("the actor's path is an arc path", Path);
			const FVector TurnedStartDirection(0., 1., 0.);
			const FVector TurnedGoalDirection(0., -1., 0.);
			AITEST_FALSE("the first plan did not leave along the turned heading", Path->GetStartDirection().Equals(TurnedStartDirection));
			StartActor->SetActorRotation(TurnedStartDirection.Rotation());
			StartActor->OtherActor->SetActorRotation(TurnedGoalDirection.Rotation());

			FPathFindingQuery Repath(nullptr, *World.NavMesh, Path->GetStartLocation(), Path->GetEndLocation());
			Repath.SetPathInstanceToUpdate(StartActor->LastPath);
			AITEST_TRUE("the repath succeeds", World.NavSys->FindPathSync(Repath).IsSuccessful());
			AITEST_TRUE("the repath keeps the old start heading", !Path->GetStartDirection().Equals(TurnedStartDirection));
			StartActor->LastPath->DoneUpdating(ENavPathUpdateType::NavigationChanged);
			// The headings are set before the plan runs, so they say nothing about it on their own.
			AITEST_TRUE("the plan after the repath produced an arc path", StartActor->bHasArcPath);
			AITEST_TRUE("the plan after the repath leaves along the start actor's heading", Path->GetStartDirection().Equals(TurnedStartDirection));
			AITEST_TRUE("the plan after the repath arrives along the goal actor's heading", Path->GetGoalDirection().Equals(TurnedGoalDirection));
			// The headings above are what the plan was asked for; the chords are what it did.
			const TArray<FNavPathPoint>& Points = Path->GetPathPoints();
			AITEST_TRUE("the plan has a first and a last chord", Points.Num() >= 2);
			const FVector FirstChord = (Points[1].Location - Points[0].Location).GetSafeNormal2D();
			const FVector LastChord = (Points.Last().Location - Points[Points.Num() - 2].Location).GetSafeNormal2D();
			AITEST_TRUE("the first chord follows the start actor's heading", FVector::DotProduct(FirstChord, TurnedStartDirection) > MinChordDot);
			AITEST_TRUE("the last chord follows the goal actor's heading", FVector::DotProduct(LastChord, TurnedGoalDirection) > MinChordDot);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorRepathPlansWithTurnedActors
		, "System.AI.NavDrivablePath.Path.TestingActorRepathPlansWithTurnedActors"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** The base can search from an actor whose OtherActor names a third actor; the plan after a repath takes the searched goal's heading. */
	struct FNavDrivablePathTest_TestingActorRepathPlansTowardTheSearchedGoal : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			ANavigationTestingActor* const GoalActor = StartActor->OtherActor;
			ANavigationTestingActor* const Bystander = World.World->SpawnActor<ANavigationTestingActor>(GoalActor->GetActorLocation()
				, FRotator::ZeroRotator);
			AITEST_NOT_NULL("the third actor spawns", Bystander);
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the pair plans an arc path", StartActor->bHasArcPath);
			// Pairs the start actor with the third actor while the goal actor still pairs with the start actor, whose update then searches
			// from the start actor to the goal actor.
			StartActor->OtherActor = Bystander;
			GoalActor->UpdatePathfinding();
			AITEST_TRUE("the start actor plans an arc path to the goal actor", StartActor->bHasArcPath && StartActor->LastPath.IsValid());
			const FArcNavMeshPath* const Path = StartActor->LastPath->CastPath<FArcNavMeshPath>();
			AITEST_NOT_NULL("the actor's path is an arc path", Path);
			const FVector TurnedGoalDirection(0., -1., 0.);
			const FVector TurnedBystanderDirection(0., 1., 0.);
			GoalActor->SetActorRotation(TurnedGoalDirection.Rotation());
			Bystander->SetActorRotation(TurnedBystanderDirection.Rotation());

			FPathFindingQuery Repath(nullptr, *World.NavMesh, Path->GetStartLocation(), Path->GetEndLocation());
			Repath.SetPathInstanceToUpdate(StartActor->LastPath);
			AITEST_TRUE("the repath succeeds", World.NavSys->FindPathSync(Repath).IsSuccessful());
			StartActor->LastPath->DoneUpdating(ENavPathUpdateType::NavigationChanged);
			AITEST_TRUE("the plan after the repath produced an arc path", StartActor->bHasArcPath);
			AITEST_TRUE("the plan after the repath arrives along the searched goal's heading", Path->GetGoalDirection().Equals(TurnedGoalDirection));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorRepathPlansTowardTheSearchedGoal
		, "System.AI.NavDrivablePath.Path.TestingActorRepathPlansTowardTheSearchedGoal"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** A failed in-place repath leaves the path invalid with its arc plan pending; the failure event drops the old plan. */
	struct FNavDrivablePathTest_TestingActorClearsPlanAfterFailedInPlaceRepath : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the start actor finds a path", StartActor->bPathExist && StartActor->LastPath.IsValid());
			AITEST_TRUE("the start actor plans an arc path", StartActor->bHasArcPath);
			const FArcNavMeshPath* const Path = StartActor->LastPath->CastPath<FArcNavMeshPath>();
			AITEST_NOT_NULL("the actor's path is an arc path", Path);

			// The navigation system resets a path in place before refilling it; a failed search leaves it in this state and fires the event.
			StartActor->LastPath->ResetForRepath();
			AITEST_FALSE("the reset leaves the path invalid", Path->IsValid());
			AITEST_TRUE("the reset leaves the plan pending", Path->IsArcPlanPending());
			StartActor->LastPath->RePathFailed();
			AITEST_FALSE("the failure event clears the path status", StartActor->bPathExist);
			AITEST_EQUAL("the failure event clears the cost", StartActor->PathCost, 0.);
			AITEST_FALSE("the failure event drops the arc path", StartActor->bHasArcPath);
			AITEST_EQUAL("the failure event drops the plan stats", StartActor->PlanStats.Stage, ENavDrivablePathPlanStage::None);
			AITEST_EQUAL("the failure event drops the navmesh path points", StartActor->GetNavMeshPathPoints().Num(), 0);
			AITEST_TRUE("the plan stays pending until the path is valid again", Path->IsArcPlanPending());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorClearsPlanAfterFailedInPlaceRepath
		, "System.AI.NavDrivablePath.Path.TestingActorClearsPlanAfterFailedInPlaceRepath"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/** The base clears the path without a search when neither actor is the search start; the plan state and the status follow it. */
	struct FNavDrivablePathTest_TestingActorDropsThePlanWithTheClearedPath : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the start actor plans an arc path", StartActor->bHasArcPath && StartActor->LastPath.IsValid());
			AITEST_TRUE("the start actor reports the search", StartActor->bPathExist && StartActor->PathCost > 0.);

			StartActor->bSearchStart = false;
			StartActor->OtherActor->bSearchStart = false;
			StartActor->UpdatePathfinding();
			AITEST_FALSE("the base dropped the path", StartActor->LastPath.IsValid());
			AITEST_FALSE("the clear drops the arc path", StartActor->bHasArcPath);
			AITEST_EQUAL("the clear drops the plan stats", StartActor->PlanStats.Stage, ENavDrivablePathPlanStage::None);
			AITEST_EQUAL("the clear drops the navmesh path points", StartActor->GetNavMeshPathPoints().Num(), 0);
			AITEST_TRUE("the clear drops the path status", !StartActor->bPathExist && StartActor->PathCost == 0.);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorDropsThePlanWithTheClearedPath
		, "System.AI.NavDrivablePath.Path.TestingActorDropsThePlanWithTheClearedPath"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

	/**
	 * The base applies its backtracking, cost-limit and string-pulling settings after the derived query created the path, and a repath
	 * rebuilds its query from the path's copy; the copy has to carry them.
	 */
	struct FNavDrivablePathTest_TestingActorPathCarriesTheSearchSettings : FAITestBase
	{
		/** Unlike the base's default of -1, which stands for the navmesh's own tolerance. */
		static constexpr float StringPullingHeightToleranceUU = 12.5f;
		/** Finite, unlike the base's default of FLT_MAX, which leaves the query's cost limit at its maximum. */
		static constexpr float CostLimitFactor = 2.f;

		virtual bool InstantTest() override
		{
			FTestRecastWorld World(MakeWorldMap(Maps::MakeOpenRoom()));
			AITEST_TRUE("the navmesh world builds", World.Setup(GetTestRunner()));
			ANavDrivablePathTestingActor* const StartActor = SpawnTestingActorPair(World);
			AITEST_NOT_NULL("the testing actors spawn", StartActor);
			StartActor->bBacktracking = true;
			StartActor->CostLimitFactor = CostLimitFactor;
			StartActor->StringPullingHeightTolerance = StringPullingHeightToleranceUU;
			StartActor->UpdatePathfinding();
			AITEST_TRUE("the start actor finds a path", StartActor->bPathExist && StartActor->LastPath.IsValid());
			const FPathFindingQueryData QueryData = StartActor->LastPath->GetQueryData();
			AITEST_TRUE("the path's query filter backtracks", QueryData.QueryFilter.IsValid() && QueryData.QueryFilter->IsBacktrackingEnabled());
			// The unconfigured limit is FLT_MAX, below the double maximum, so the limit is checked against the base's own formula.
			const FVector::FReal ExpectedCostLimit = FPathFindingQuery::ComputeCostLimitFromHeuristic(QueryData.StartLocation, QueryData.EndLocation
				, QueryData.QueryFilter->GetHeuristicScale(), CostLimitFactor, StartActor->MinimumCostLimit);
			AITEST_EQUAL("the path's query has the actor's cost limit", QueryData.CostLimit, ExpectedCostLimit);
			AITEST_EQUAL("the path's query has the actor's string-pulling tolerance", QueryData.StringPullingHeightTolerance
				, static_cast<FVector::FReal>(StringPullingHeightToleranceUU));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FNavDrivablePathTest_TestingActorPathCarriesTheSearchSettings
		, "System.AI.NavDrivablePath.Path.TestingActorPathCarriesTheSearchSettings"
		, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);
}

#endif // WITH_AUTOMATION_TESTS && WITH_RECAST && WITH_EDITOR
