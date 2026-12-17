// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AI/Navigation/NavigationTypes.h"
#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Logging/LogVerbosity.h"
#include "Math/Box2D.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathFreeSpace.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathPlanner.h"
#include "NavDrivablePathTestGrid.h"
#include "NavDrivablePathTestNavMesh.h"
#include "NavDrivablePathTestScenario.h"
#include "NavDrivablePathTestsCommon.h"
#include "NavDrivablePathTypes.h"

namespace UE::NavDrivablePath::Test
{
	namespace
	{
		/** Turning radius of the hand-built free-space test. */
		constexpr float PipelineSmallTurnRadius = 2.f;

		/** Turning radius of the straight-corridor test. */
		constexpr float PipelineStraightCorridorTurnRadius = 3.f;

		/** Slack of a path length compared with the straight line. */
		constexpr double PipelineLengthTolerance = 1e-6;

		/** Slack of a corridor portal's distance to a location compared with the portal ranked nearest. */
		constexpr double PipelineDistanceTolerance = 1e-9;

		/** Fraction over the straight line a path on a straight corridor may run. */
		constexpr double PipelineLengthSlackFraction = 0.05;

		/** Columns and rows of the doorway hairpin map, which is shallower than the preset maps. */
		constexpr int32 DoorwayHairpinColumns = 120;
		constexpr int32 DoorwayHairpinRows = 42;

		/** Solves an attempt may spend past its budget: the solve in flight, and its slope-corrected second solve. */
		constexpr int32 PipelineSolveOvershoot = 2;

		/** A call time far below what any solve takes, in milliseconds, so only the floor of solves keeps a call going. */
		constexpr float PipelineTinyPlanMilliseconds = 1.e-6f;

		/** A call time no test plan comes near, in milliseconds. */
		constexpr float PipelineRoomyPlanMilliseconds = 60000.f;

		/** The call's floor of solves the time-budget test sets, fewer than the narrow U-turn's call spends. */
		constexpr int32 PipelinePlanTimeMinSolves = 10;

		/** Solves the U-turn's attempts must each spend for a budget to fall inside one of them. */
		constexpr int32 PipelineMinAttemptSolves = 10;

		/** Settings of the new limits that never bind: a budget no plan spends and word turns no word reaches, in degrees. */
		constexpr int32 PipelineUnboundPlanSolves = 1 << 30;
		constexpr float PipelineUnboundPlanMilliseconds = 1.e7f;
		constexpr float PipelineUnboundWordTurnInDegrees = 1.e6f;

		/** The chain check the loop test sets, in degrees: no loop, and every turn a car needs. */
		constexpr float PipelineMaxChainExtraTurnInDegrees = 180.f;

		/** Width of the street round the block, under the twice HandBuiltTurnRadiusInCm a turn on the spot needs: the goal behind is reached round the block. */
		constexpr double PipelineBlockStreetWidthInCm = 700.;

		/** Plans a hand-built case through the prebuilt overload. */
		bool PlanHandBuiltCase(const FHandBuiltCase& Case, const FNavDrivablePathPlanParams& Params, FPlanResult& OutResult)
		{
			return FPlanner().Plan(Case.FreeSpace, Case.Route, ToDirectedLocation(Case.Start), ToDirectedLocation(Case.Goal), Params, OutResult);
		}

		/**
		 * True when the paths start at the same state and hold the same primitives, type, radius and length, within PipelineLengthTolerance,
		 * which also bounds the start headings' difference in radians.
		 */
		bool ArePipelineTestPathsEqual(const FArcPath& A, const FArcPath& B)
		{
			if (A.Primitives.Num() != B.Primitives.Num() || !A.Start.Equals(B.Start, PipelineLengthTolerance, PipelineLengthTolerance))
			{
				return false;
			}

			for (int32 Index = 0; Index < A.Primitives.Num(); ++Index)
			{
				const FArcPath::FPrimitive& PrimitiveA = A.Primitives[Index];
				const FArcPath::FPrimitive& PrimitiveB = B.Primitives[Index];
				if (PrimitiveA.Type != PrimitiveB.Type || !FMath::IsNearlyEqual(PrimitiveA.Radius, PrimitiveB.Radius, PipelineLengthTolerance)
					|| !FMath::IsNearlyEqual(PrimitiveA.Length, PrimitiveB.Length, PipelineLengthTolerance))
				{
					return false;
				}
			}

			return true;
		}

		/** Returns true when the center of some corridor polygon lies in Box. */
		bool DoesCorridorEnter(const FTestNavMesh& Mesh, const FTestCorridor& Corridor, const FBox2D& Box)
		{
			for (const int32 PolyIndex : Corridor.Polys)
			{
				if (Box.IsInside(Mesh.Polys[PolyIndex].Center))
				{
					return true;
				}
			}

			return false;
		}

		/** Returns true when no portal of the corridor is nearer Location than the given one, within PipelineDistanceTolerance. */
		bool IsNearestCorridorPortal(const FTestNavMesh& Mesh, const FTestCorridor& Corridor, const FVector2D& Location, const int32 PortalIndex)
		{
			const FTestNavMesh::FPortal& Nearest = Mesh.Portals[PortalIndex];
			const double NearestDistance = Planar::DistancePointToSegment(Location, Nearest.EndA, Nearest.EndB);
			for (const int32 Other : Corridor.Portals)
			{
				const FTestNavMesh::FPortal& Portal = Mesh.Portals[Other];
				if (Planar::DistancePointToSegment(Location, Portal.EndA, Portal.EndB) < NearestDistance - PipelineDistanceTolerance)
				{
					return false;
				}
			}

			return true;
		}

		/**
		 * A hairpin into the only doorway of the goal. Lane A runs west from the start room into the side lane S, which drops through an
		 * opening into the tunnel T, the only entrance of the goal, running east. The polygon search takes A, S, the opening and T, a U-turn
		 * the lattice cannot drive; its blocked station lands beside the tunnel mouth, so the portal nearest it is the tunnel's, which no
		 * corridor avoids. A north hall joins the start room to the top of S, so a corridor that avoids the portal from A into S enters S
		 * heading south.
		 */
		FTestMap MakeDoorwayHairpin()
		{
			FTestGrid Grid(DoorwayHairpinColumns, DoorwayHairpinRows);
			Grid.FillAll(true);
			// Carves the start room, the north hall, lane S, lane A, the opening and tunnel T, in that order.
			Grid.FillRect(90, 3, 118, 31, false);
			Grid.FillRect(55, 3, 90, 13, false);
			Grid.FillRect(55, 12, 64, 31, false);
			Grid.FillRect(56, 26, 90, 31, false);
			Grid.FillRect(56, 31, 63, 33, false);
			Grid.FillRect(56, 33, 118, 40, false);
			return FTestMap{ Grid, FDirectedLocation2D(FVector2D(100., 28.5), -UE_DOUBLE_HALF_PI), FDirectedLocation2D(FVector2D(110., 36.5), 0.) };
		}
	}

	struct FNavDrivablePathTest_PipelineHairpinTrapIsRejectedByTheCornerCheckAndSolvedByTheRetry : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeHairpinTrap(), Maps::AgentRadiusInCells, nullptr, Scenario));
			// Bounds the hairpin of the hairpin trap, measured before erosion.
			const FBox2D Hairpin(FVector2D(40., 25.), FVector2D(70., 37.));
			AITEST_TRUE("the polygon search picks the hairpin", DoesCorridorEnter(Scenario.Mesh, Scenario.Corridor, Hairpin));

			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.MaxRetries = 0;
			FRetryPlanOutcome Single;
			PlanWithRetries(Scenario, Params, Single);
			AITEST_FALSE("the hairpin admits no path at R = 6", Single.Last.bPlanned);
			AITEST_EQUAL("the corner check rejected it", Single.Last.Result.Stats.NumCornerRejections, 1);
			AITEST_EQUAL("before any solve", Single.Last.Result.Stats.NumSolves, 0);
			AITEST_TRUE("the rejected corner is named", Single.Last.Result.BlockedLocation.IsSet());

			Params.MaxRetries = 3;
			FRetryPlanOutcome Retried;
			PlanWithRetries(Scenario, Params, Retried);
			AITEST_TRUE("the retry finds the detour", Retried.Last.bPlanned);
			AITEST_TRUE("after at least one retry", Retried.AttemptResults.Num() >= 2 && Retried.ExcludedPortals.Num() >= 1);
			AITEST_TRUE("every excluded portal left a corridor", Retried.DroppedPortals.IsEmpty());
			AITEST_FALSE("the final corridor avoids the hairpin", DoesCorridorEnter(Scenario.Mesh, Retried.Corridor, Hairpin));
			AITEST_TRUE("the path runs from start to goal", IsContinuous(Retried.Last.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh"
				, IsPathInsideMesh(Scenario.Mesh, Retried.Last.Result.ArcPath, SampleStepInCells, InsideTolerance));

			AITEST_TRUE("the excluded portal is the corridor portal nearest the rejected corner", IsNearestCorridorPortal(Scenario.Mesh
				, Scenario.Corridor, Retried.AttemptResults[0].BlockedLocation.GetValue(), Retried.ExcludedPortals[0]));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineHairpinTrapIsRejectedByTheCornerCheckAndSolvedByTheRetry
		, "System.AI.NavDrivablePath.Pipeline.HairpinTrapIsRejectedByTheCornerCheckAndSolvedByTheRetry");

	struct FNavDrivablePathTest_PipelineSliverStreetUsesTheFreeSpaceBesideTheRoute : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeSliverStreet(), Maps::AgentRadiusInCells, nullptr, Scenario));
			const FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			const FPlanOutcome AlongRoute = PlanAlongRoute(Scenario, Params);
			AITEST_TRUE("the plan succeeds", AlongRoute.bPlanned);
			AITEST_TRUE("the path runs from start to goal", IsContinuous(AlongRoute.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh", IsPathInsideMesh(Scenario.Mesh, AlongRoute.Result.ArcPath, SampleStepInCells, InsideTolerance));
			AITEST_TRUE("the slivers gave many stations", AlongRoute.Result.Stats.NumStations > 5);
			AITEST_TRUE("the free space is wider than the corridor", AlongRoute.Result.Stats.NumFreeSpacePolys > Scenario.Corridor.Polys.Num());

			// Inside the corridor polygons alone a plan exists too.
			FPolygonFreeSpace CorridorOnly(Params.GetFreeSpaceBucketSize(), Params.ContainmentTolerance);
			MakeFreeSpaceFromPolys(Scenario.Mesh, Scenario.Corridor.Polys, CorridorOnly);
			FPlanResult Restricted;
			const FPlanner Planner;
			const bool bRestricted = Planner.Plan(CorridorOnly
				, Scenario.Route
				, ToDirectedLocation(Scenario.Start)
				, ToDirectedLocation(Scenario.Goal)
				, Params
				, Restricted);
			AITEST_TRUE("the corridor polygons alone plan too", bRestricted);
			// The search weights its heuristic (HeuristicScale), so it promises no shortest path and the lengths are reported, not ordered.
			AITEST_INFO(FString::Printf(TEXT("path length %.3f on the wider free space, %.3f on the corridor polygons alone")
				, AlongRoute.Result.ArcPath.GetLength(), Restricted.ArcPath.GetLength()));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineSliverStreetUsesTheFreeSpaceBesideTheRoute
		, "System.AI.NavDrivablePath.Pipeline.SliverStreetUsesTheFreeSpaceBesideTheRoute");

	struct FNavDrivablePathTest_PipelineSolveBudgetEndsTheAttempt : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			FNavDrivablePathPlanParams TinyBudget = MakeCellUnitParams(Maps::TurnRadiusInCells);
			TinyBudget.MaxSolves = 2;
			const FPlanOutcome Outcome = PlanAlongRoute(Scenario, TinyBudget);
			AITEST_FALSE("two solves plan nothing", Outcome.bPlanned);
			AITEST_EQUAL("no stage produced a result"
				, static_cast<int32>(Outcome.Result.Stats.Stage), static_cast<int32>(ENavDrivablePathPlanStage::None));
			AITEST_TRUE("the budget stopped the search before the next solve"
				, Outcome.Result.Stats.NumSolves >= 2 && Outcome.Result.Stats.NumSolves <= 3);
			AITEST_FALSE("a spent budget names no blocked location", Outcome.Result.BlockedLocation.IsSet());
			AITEST_TRUE("stations and junctions were counted", Outcome.Result.Stats.NumStations > 0 && Outcome.Result.Stats.NumJunctions > 2);

			const FPlanOutcome Full = PlanAlongRoute(Scenario, MakeCellUnitParams(Maps::TurnRadiusInCells));
			AITEST_TRUE("the default budget plans", Full.bPlanned);
			AITEST_TRUE("in a lattice stage", IsLatticeStage(Full.Result.Stats.Stage));
			AITEST_TRUE("the debug geometry lists the route, stations, sampled junctions and the chain"
				, Full.Debug.Route.Num() == Scenario.Route.Num() && Full.Debug.Stations.Num() == Full.Result.Stats.NumStations
					&& Full.Debug.SampledJunctions.Num() == Full.Result.Stats.NumJunctions && Full.Debug.Junctions.Num() >= 2);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineSolveBudgetEndsTheAttempt
		, "System.AI.NavDrivablePath.Pipeline.SolveBudgetEndsTheAttempt");

	struct FNavDrivablePathTest_PipelineRejectsAShortRouteAndANonPositiveRadius : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeCellUnitParams(PipelineSmallTurnRadius);
			FPolygonFreeSpace FreeSpace(Params.MinTurnRadius, Params.ContainmentTolerance);
			AddRectangle(FreeSpace, 0., 0., 10., 10.);
			const FDirectedLocation Start = ToDirectedLocation(FDirectedLocation2D(FVector2D(1., 5.), 0.));
			const FDirectedLocation Goal = ToDirectedLocation(FDirectedLocation2D(FVector2D(9., 5.), 0.));
			const FPlanner Planner;
			FPlanResult Result;

			const FVector2D OnePoint[1] = { FVector2D(1., 5.) };
			AITEST_FALSE("a route of one point does not plan", Planner.Plan(FreeSpace, OnePoint, Start, Goal, Params, Result));
			AITEST_EQUAL("no stage ran", static_cast<int32>(Result.Stats.Stage), static_cast<int32>(ENavDrivablePathPlanStage::None));

			const FVector2D Route[2] = { FVector2D(1., 5.), FVector2D(9., 5.) };
			GetTestRunner().AddExpectedMessage(TEXT("rejected its parameters"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			AITEST_FALSE("a non-positive radius does not plan", Planner.Plan(FreeSpace, Route, Start, Goal, MakeCellUnitParams(0.f), Result));
			AITEST_EQUAL("no stage ran either", static_cast<int32>(Result.Stats.Stage), static_cast<int32>(ENavDrivablePathPlanStage::None));

			AITEST_TRUE("the same route plans at a positive radius", Planner.Plan(FreeSpace, Route, Start, Goal, Params, Result));
			AITEST_TRUE("the path is the straight line", FMath::IsNearlyEqual(Result.ArcPath.GetLength(), 8., PipelineLengthTolerance));
			AITEST_TRUE("a free-space plan lists no navmesh corridor", Result.PathCorridor.IsEmpty());

			// Repeated route points are dropped: a route of one point written twice is still one point, and a repeated vertex hides no corner.
			const FVector2D Repeated[2] = { FVector2D(1., 5.), FVector2D(1., 5.) };
			AITEST_FALSE("a route of one point written twice does not plan"
				, Planner.Plan(FreeSpace, Repeated, Start, Goal, Params, Result));
			const FVector2D Doubled[4] = { FVector2D(1., 5.), FVector2D(5., 5.), FVector2D(5., 5.), FVector2D(9., 5.) };
			FPlanDebugGeometry Debug;
			AITEST_TRUE("a route with a repeated vertex plans"
				, Planner.Plan(FreeSpace, Doubled, Start, Goal, Params, Result, &Debug));
			AITEST_EQUAL("with the repeated point dropped from the route", Debug.Route.Num(), 3);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineRejectsAShortRouteAndANonPositiveRadius
		, "System.AI.NavDrivablePath.Pipeline.RejectsAShortRouteAndANonPositiveRadius");

	struct FNavDrivablePathTest_PipelineStraightCorridorWithAlignedStatesIsNearlyStraight : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A notch on the bottom edge splits the room into three rectangles, the halves and the column above the notch, joined by two portals.
			FTestGrid Grid(40, 12);
			Grid.FillRect(20, 0, 21, 3, true);
			FTestScenario Scenario;
			BuildRectangleNavMesh(Grid, Scenario.Mesh);
			Scenario.Start = FDirectedLocation2D(FVector2D(3., 6.), 0.);
			Scenario.Goal = FDirectedLocation2D(FVector2D(37., 6.), 0.);
			AITEST_TRUE("a corridor exists", TryFindScenarioRoute(Scenario));
			AITEST_TRUE("the corridor crosses a portal", Scenario.Corridor.Portals.Num() >= 1);
			AITEST_EQUAL("the route is the straight line", Scenario.Route.Num(), 2);

			const FPlanOutcome Outcome = PlanAlongRoute(Scenario, MakeCellUnitParams(PipelineStraightCorridorTurnRadius));
			AITEST_TRUE("the plan succeeds", Outcome.bPlanned);
			AITEST_TRUE("the path runs from start to goal", IsContinuous(Outcome.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh", IsPathInsideMesh(Scenario.Mesh, Outcome.Result.ArcPath, SampleStepInCells, InsideTolerance));
			const double StraightLength = FVector2D::Distance(Scenario.Start.Location, Scenario.Goal.Location);
			AITEST_TRUE("the path is within the slack of the straight line"
				, Outcome.Result.ArcPath.GetLength() < StraightLength * (1. + PipelineLengthSlackFraction));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineStraightCorridorWithAlignedStatesIsNearlyStraight
		, "System.AI.NavDrivablePath.Pipeline.StraightCorridorWithAlignedStatesIsNearlyStraight");

	struct FNavDrivablePathTest_PipelineRanksThePortalNearestTheBlockedLocationOrTheNarrowestFirst : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const TArray<FNavigationPortalEdge> Edges =
			{
				FNavigationPortalEdge(FVector(10., 0., 0.), FVector(10., 20., 0.), 1)
				, FNavigationPortalEdge(FVector(30., 0., 0.), FVector(30., 4., 0.), 2)
				, FNavigationPortalEdge(FVector(50., 0., 0.), FVector(50., 12., 0.), 3)
			};

			TArray<int32> Ranked;
			FPlanner::RankPortalsToExclude(Edges, TOptional<FVector2D>(), Ranked);
			AITEST_TRUE("the narrowest portal first when nothing is blocked", Ranked == TArray<int32>({ 1, 2, 0 }));
			FPlanner::RankPortalsToExclude(Edges, TOptional<FVector2D>(FVector2D(47., 30.)), Ranked);
			AITEST_TRUE("the portal nearest the blocked location first", Ranked == TArray<int32>({ 2, 1, 0 }));
			FPlanner::RankPortalsToExclude(Edges, TOptional<FVector2D>(FVector2D(20., 2.)), Ranked);
			AITEST_TRUE("the first of equally near portals first", Ranked == TArray<int32>({ 0, 1, 2 }));
			FPlanner::RankPortalsToExclude(TConstArrayView<FNavigationPortalEdge>(), TOptional<FVector2D>(), Ranked);
			AITEST_TRUE("nothing for no edges", Ranked.IsEmpty());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineRanksThePortalNearestTheBlockedLocationOrTheNarrowestFirst
		, "System.AI.NavDrivablePath.Pipeline.RanksThePortalNearestTheBlockedLocationOrTheNarrowestFirst");

	struct FNavDrivablePathTest_PipelineRetryDropsAPortalThatLeavesNoCorridorForTheNextRanked : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(MakeDoorwayHairpin(), Maps::AgentRadiusInCells, nullptr, Scenario));
			// Bounds lane A of the doorway hairpin, measured after erosion.
			const FBox2D LaneA(FVector2D(63., 27.), FVector2D(91., 30.));
			AITEST_TRUE("the polygon search picks lane A", DoesCorridorEnter(Scenario.Mesh, Scenario.Corridor, LaneA));

			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.MaxRetries = 3;
			FRetryPlanOutcome Retried;
			PlanWithRetries(Scenario, Params, Retried);
			AITEST_EQUAL("the corner check let the hairpin through", Retried.AttemptResults[0].Stats.NumCornerRejections, 0);
			AITEST_TRUE("the blocked station is named", Retried.AttemptResults[0].BlockedLocation.IsSet());
			AITEST_EQUAL("one portal left no corridor", Retried.DroppedPortals.Num(), 1);
			AITEST_EQUAL("the next ranked portal was excluded instead", Retried.ExcludedPortals.Num(), 1);
			AITEST_TRUE("the retry plans", Retried.Last.bPlanned);
			AITEST_EQUAL("on the first retry", Retried.AttemptResults.Num(), 2);
			AITEST_FALSE("the final corridor avoids lane A", DoesCorridorEnter(Scenario.Mesh, Retried.Corridor, LaneA));
			AITEST_TRUE("the path runs from start to goal", IsContinuous(Retried.Last.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh"
				, IsPathInsideMesh(Scenario.Mesh, Retried.Last.Result.ArcPath, SampleStepInCells, InsideTolerance));

			AITEST_TRUE("the dropped portal is the corridor portal nearest the blocked station", IsNearestCorridorPortal(Scenario.Mesh
				, Scenario.Corridor, Retried.AttemptResults[0].BlockedLocation.GetValue(), Retried.DroppedPortals[0]));
			// Bounds the tunnel mouth of the doorway hairpin, measured after erosion.
			const FBox2D TunnelMouth(FVector2D(61., 33.), FVector2D(63., 40.));
			AITEST_TRUE("and leads into the tunnel", TunnelMouth.IsInside(Scenario.Mesh.Portals[Retried.DroppedPortals[0]].GetMidpoint()));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineRetryDropsAPortalThatLeavesNoCorridorForTheNextRanked
		, "System.AI.NavDrivablePath.Pipeline.RetryDropsAPortalThatLeavesNoCorridorForTheNextRanked");

	struct FNavDrivablePathTest_PipelineCorridorSearchKeepsEveryEntryIntoAPolygon : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A hall 20 long is entered from the start room through a stub at either end and left at its far right. The near stub reaches
			// the hall at cost 1.5 and the far stub at 20.0, but the midpoint route to the exit is 21.0 through the near stub and 20.7
			// through the far one. A search that keeps one entry per polygon never reconsiders the hall and picks the near stub.
			FTestNavMesh Mesh;
			const FVector2D StartRoom[4] = { FVector2D(0., -1.), FVector2D(20., -1.), FVector2D(20., 0.), FVector2D(0., 0.) };
			const FVector2D NearStub[4] = { FVector2D(0., 0.), FVector2D(1., 0.), FVector2D(1., 1.), FVector2D(0., 1.) };
			const FVector2D FarStub[4] = { FVector2D(19., 0.), FVector2D(20., 0.), FVector2D(20., 1.), FVector2D(19., 1.) };
			const FVector2D Hall[4] = { FVector2D(0., 1.), FVector2D(20., 1.), FVector2D(20., 2.), FVector2D(0., 2.) };
			const FVector2D Exit[4] = { FVector2D(20., 1.), FVector2D(21., 1.), FVector2D(21., 2.), FVector2D(20., 2.) };
			const int32 StartRoomPoly = Mesh.AddPoly(StartRoom);
			const int32 NearStubPoly = Mesh.AddPoly(NearStub);
			const int32 FarStubPoly = Mesh.AddPoly(FarStub);
			const int32 HallPoly = Mesh.AddPoly(Hall);
			const int32 ExitPoly = Mesh.AddPoly(Exit);
			Mesh.AddPortal(StartRoomPoly, NearStubPoly, FVector2D(0., 0.), FVector2D(1., 0.));
			Mesh.AddPortal(StartRoomPoly, FarStubPoly, FVector2D(19., 0.), FVector2D(20., 0.));
			Mesh.AddPortal(NearStubPoly, HallPoly, FVector2D(0., 1.), FVector2D(1., 1.));
			Mesh.AddPortal(FarStubPoly, HallPoly, FVector2D(19., 1.), FVector2D(20., 1.));
			Mesh.AddPortal(HallPoly, ExitPoly, FVector2D(20., 1.), FVector2D(20., 2.));

			FTestCorridor Corridor;
			AITEST_TRUE("a corridor exists", FindCorridor(Mesh, FVector2D(0.5, -0.5), FVector2D(20.5, 1.5), TConstArrayView<int32>(), Corridor));
			const TArray<int32> Expected = { StartRoomPoly, FarStubPoly, HallPoly, ExitPoly };
			AITEST_TRUE("the corridor enters the hall through the far stub", Corridor.Polys == Expected);
			AITEST_EQUAL("crossing three portals", Corridor.Portals.Num(), 3);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineCorridorSearchKeepsEveryEntryIntoAPolygon
		, "System.AI.NavDrivablePath.Pipeline.CorridorSearchKeepsEveryEntryIntoAPolygon");

	struct FNavDrivablePathTest_PipelineSparseLatticeRunsFirstAndTheDenseOneFollows : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.bBandFirstAttempt = false;
			Params.bSparseFirstAttempt = false;
			const FPlanOutcome Dense = PlanAlongRoute(Scenario, Params);
			AITEST_TRUE("the dense lattice plans the L corridor without a sparse attempt"
				, Dense.bPlanned && Dense.Result.Stats.NumSparseAttempts == 0);

			Params.bSparseFirstAttempt = true;
			const FPlanOutcome Sparse = PlanAlongRoute(Scenario, Params);
			AITEST_TRUE("the sparse lattice plans the L corridor"
				, Sparse.bPlanned && Sparse.Result.Stats.Stage == ENavDrivablePathPlanStage::SparseLatticeOnPolygons);
			AITEST_EQUAL("one sparse attempt", Sparse.Result.Stats.NumSparseAttempts, 1);
			AITEST_EQUAL("no sparse solve was lost", Sparse.Result.Stats.NumFailedAttemptSolves, 0);
			AITEST_TRUE("with fewer junctions than the dense lattice", Sparse.Result.Stats.NumJunctions < Dense.Result.Stats.NumJunctions);

			// One junction per station, at the route point facing along the route, cannot turn the zigzag's corners; the dense lattice can.
			FTestScenario Zigzag;
			AITEST_TRUE("a zigzag corridor exists", TryBuildScenario(Maps::MakeZigzag(), Maps::AgentRadiusInCells, nullptr, Zigzag));
			Params.SparsePositionsPerStation = 1;
			Params.SparseHeadingsPerStation = 1;
			const FPlanOutcome Fallback = PlanAlongRoute(Zigzag, Params);
			AITEST_TRUE("the dense lattice plans after the sparse one fails"
				, Fallback.bPlanned && Fallback.Result.Stats.Stage == ENavDrivablePathPlanStage::LatticeOnPolygons);
			AITEST_EQUAL("one sparse attempt", Fallback.Result.Stats.NumSparseAttempts, 1);
			AITEST_TRUE("the failed sparse solves are kept", Fallback.Result.Stats.NumFailedAttemptSolves >= 1);
			AITEST_TRUE("the counters describe the dense attempt", Fallback.Result.Stats.NumJunctions > Fallback.Result.Stats.NumStations + 2);

			// A sparse lattice no coarser than the dense one is skipped.
			Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.bBandFirstAttempt = false;
			Params.bSparseFirstAttempt = true;
			Params.SparsePositionsPerStation = Params.PositionsPerStation;
			Params.SparseHeadingsPerStation = Params.HeadingsPerStation;
			Params.SparseStationSpacingInRadii = Params.StationSpacingInRadii;
			AITEST_FALSE("equal settings give no sparse lattice", Params.HasSparseLattice());
			AITEST_EQUAL("so no sparse attempt runs", PlanAlongRoute(Scenario, Params).Result.Stats.NumSparseAttempts, 0);

			// The corner check reads no lattice setting, so the hairpin's rejection is counted once and the dense lattice is not tried.
			FTestScenario Hairpin;
			AITEST_TRUE("a hairpin corridor exists", TryBuildScenario(Maps::MakeHairpinTrap(), Maps::AgentRadiusInCells, nullptr, Hairpin));
			Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.bBandFirstAttempt = false;
			Params.bSparseFirstAttempt = true;
			Params.MaxRetries = 0;
			FRetryPlanOutcome Rejected;
			PlanWithRetries(Hairpin, Params, Rejected);
			AITEST_FALSE("the hairpin admits no path at R = 6", Rejected.Last.bPlanned);
			AITEST_EQUAL("one corner rejection", Rejected.Last.Result.Stats.NumCornerRejections, 1);
			AITEST_EQUAL("one sparse attempt", Rejected.Last.Result.Stats.NumSparseAttempts, 1);
			AITEST_EQUAL("before any solve", Rejected.Last.Result.Stats.NumSolves, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineSparseLatticeRunsFirstAndTheDenseOneFollows
		, "System.AI.NavDrivablePath.Pipeline.SparseLatticeRunsFirstAndTheDenseOneFollows");

	struct FNavDrivablePathTest_PipelineBandRunsFirstAndThePolygonsFollow : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.bSparseFirstAttempt = false;
			const FPlanOutcome OnBand = PlanAlongRoute(Scenario, Params);
			AITEST_TRUE("the band plans the L corridor", OnBand.bPlanned && OnBand.Result.Stats.Stage == ENavDrivablePathPlanStage::LatticeOnBand);
			AITEST_TRUE("with its walls counted", OnBand.Result.Stats.NumBandWalls > 0);
			AITEST_EQUAL("and no failed attempt", OnBand.Result.Stats.NumFailedAttemptSolves, 0);

			// The band is clipped at FreeSpaceRangeInRadii while the polygons come whole, so the open room's start, which faces against the
			// route, needs a turnaround about two radii wide that a band of 1.5 radii cannot hold; the probe range stays below the band's.
			FTestScenario Room;
			AITEST_TRUE("an open room corridor exists", TryBuildScenario(Maps::MakeOpenRoom(), Maps::AgentRadiusInCells, nullptr, Room));
			Params.FreeSpaceRangeInRadii = 1.5f;
			Params.ProbeRangeInRadii = 1.f;
			const FPlanOutcome Fallback = PlanAlongRoute(Room, Params);
			AITEST_TRUE("the polygons plan after the band fails"
				, Fallback.bPlanned && Fallback.Result.Stats.Stage == ENavDrivablePathPlanStage::LatticeOnPolygons);
			AITEST_TRUE("the band's solves are kept", Fallback.Result.Stats.NumFailedAttemptSolves >= 1);
			AITEST_TRUE("the band built for the corridor is reported", Fallback.Result.Stats.NumBandWalls > 0);

			// With the sparse lattice on, both free spaces get a sparse attempt and the band's two attempts both count as failed.
			Params.bSparseFirstAttempt = true;
			const FPlanOutcome BandAndSparse = PlanAlongRoute(Room, Params);
			AITEST_TRUE("the polygons plan after the band's sparse and dense attempts"
				, BandAndSparse.bPlanned && IsLatticeStage(BandAndSparse.Result.Stats.Stage) && !IsBandStage(BandAndSparse.Result.Stats.Stage));
			AITEST_EQUAL("one sparse attempt per free space", BandAndSparse.Result.Stats.NumSparseAttempts, 2);
			AITEST_TRUE("more solves failed than the plain band attempt lost"
				, BandAndSparse.Result.Stats.NumFailedAttemptSolves > Fallback.Result.Stats.NumFailedAttemptSolves);

			Params.bSparseFirstAttempt = false;
			Params.bBandFirstAttempt = false;
			const FPlanOutcome OnPolygons = PlanAlongRoute(Room, Params);
			AITEST_TRUE("the polygons alone plan the same route"
				, OnPolygons.bPlanned && OnPolygons.Result.Stats.Stage == ENavDrivablePathPlanStage::LatticeOnPolygons);
			AITEST_EQUAL("with no band", OnPolygons.Result.Stats.NumBandWalls, 0);
			AITEST_EQUAL("and the same solves as the fallback's polygon attempt", OnPolygons.Result.Stats.NumSolves, Fallback.Result.Stats.NumSolves);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineBandRunsFirstAndThePolygonsFollow
		, "System.AI.NavDrivablePath.Pipeline.BandRunsFirstAndThePolygonsFollow");

	struct FNavDrivablePathTest_PipelineCallSolveBudgetIsSharedByTheAttemptsOfOneCall : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The share: an attempt gets what the call's earlier attempts left, never more than MaxSolves; 0 sets no budget.
			FNavDrivablePathPlanParams Shares;
			Shares.MaxSolves = 8000;
			AITEST_EQUAL("no budget: every attempt gets MaxSolves", Shares.GetAttemptMaxSolves(50000), 8000);
			AITEST_FALSE("... and none is ever spent", Shares.IsPlanSolveBudgetSpent(50000));
			Shares.MaxPlanSolves = 2000;
			AITEST_EQUAL("the first attempt gets the whole budget", Shares.GetAttemptMaxSolves(0), 2000);
			AITEST_EQUAL("a later one what the earlier ones left", Shares.GetAttemptMaxSolves(1500), 500);
			AITEST_EQUAL("none once it is spent, or past it", Shares.GetAttemptMaxSolves(2300), 0);
			AITEST_TRUE("spent at the budget, not under it", Shares.IsPlanSolveBudgetSpent(2000) && !Shares.IsPlanSolveBudgetSpent(1999));
			Shares.MaxPlanSolves = 20000;
			AITEST_EQUAL("a budget over MaxSolves still caps each attempt at MaxSolves", Shares.GetAttemptMaxSolves(0), 8000);

			// A U-turn in a street too narrow for it: the sparse attempt and the dense one after it both fail, and one budget bounds the two.
			const FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Street(Params);
			MakeHandBuiltNarrowUTurn(Street);
			FPlanResult SparseOnly;
			const bool bSparseOnlyPlanned = PlanHandBuiltCase(Street, Params.GetSparseParams(), SparseOnly);
			FPlanResult Free;
			const bool bFreePlanned = PlanHandBuiltCase(Street, Params, Free);
			const int32 SparseSolves = SparseOnly.Stats.NumFailedAttemptSolves;
			const int32 FreeSolves = Free.Stats.NumFailedAttemptSolves;
			AITEST_INFO(FString::Printf(TEXT("the narrow U-turn's sparse attempt spends %d solves, the call %d"), SparseSolves, FreeSolves));
			AITEST_FALSE("unbudgeted, the narrow U-turn plans neither sparse nor dense", bSparseOnlyPlanned || bFreePlanned);
			AITEST_TRUE("... both attempts spending solves", Free.Stats.NumSparseAttempts == 1 && SparseSolves >= PipelineMinAttemptSolves
				&& FreeSolves >= SparseSolves + PipelineMinAttemptSolves);
			AITEST_TRUE("... the sparse one naming where it was blocked", SparseOnly.BlockedLocation.IsSet());

			// A budget the dense attempt runs out of: the call stops there and keeps the place the sparse attempt named.
			FNavDrivablePathPlanParams PastSparse = Params;
			PastSparse.MaxPlanSolves = SparseSolves + (FreeSolves - SparseSolves) / 2;
			FPlanResult DenseCut;
			AITEST_FALSE("a budget past the sparse attempt: no plan", PlanHandBuiltCase(Street, PastSparse, DenseCut));
			AITEST_TRUE("... the call spending its budget and no more than a solve past it", DenseCut.Stats.NumFailedAttemptSolves >= PastSparse.MaxPlanSolves
				&& DenseCut.Stats.NumFailedAttemptSolves <= PastSparse.MaxPlanSolves + PipelineSolveOvershoot);
			AITEST_TRUE("... keeping the place the sparse attempt was blocked at", DenseCut.BlockedLocation.IsSet()
				&& DenseCut.BlockedLocation->Equals(SparseOnly.BlockedLocation.GetValue(), PipelineDistanceTolerance));

			// The same with a MaxSolves of just what the sparse attempt leaves: the dense attempt is not capped, yet it spends the call's budget.
			FNavDrivablePathPlanParams EvenShare = Params;
			EvenShare.MaxSolves = (FreeSolves - SparseSolves) / 2;
			EvenShare.MaxPlanSolves = SparseSolves + EvenShare.MaxSolves;
			AITEST_TRUE("a MaxSolves above the sparse attempt's solves", EvenShare.MaxSolves > SparseSolves + PipelineSolveOvershoot);
			AITEST_EQUAL("... is all the dense attempt gets", EvenShare.GetAttemptMaxSolves(SparseSolves), EvenShare.MaxSolves);
			FPlanResult EvenCut;
			AITEST_FALSE("... no plan", PlanHandBuiltCase(Street, EvenShare, EvenCut));
			AITEST_TRUE("... the call spending its budget and no more than a solve past it", EvenCut.Stats.NumFailedAttemptSolves >= EvenShare.MaxPlanSolves
				&& EvenCut.Stats.NumFailedAttemptSolves <= EvenShare.MaxPlanSolves + PipelineSolveOvershoot);
			AITEST_TRUE("... keeping the place the sparse attempt was blocked at", EvenCut.BlockedLocation.IsSet()
				&& EvenCut.BlockedLocation->Equals(SparseOnly.BlockedLocation.GetValue(), PipelineDistanceTolerance));

			// A budget inside the sparse attempt: it runs out before it is blocked anywhere, and the dense attempt never runs.
			FNavDrivablePathPlanParams InSparse = Params;
			InSparse.MaxPlanSolves = SparseSolves / 2;
			FPlanResult SparseCut;
			AITEST_FALSE("a budget inside the sparse attempt: no plan", PlanHandBuiltCase(Street, InSparse, SparseCut));
			AITEST_TRUE("... the sparse attempt spending the budget, the dense one never run", SparseCut.Stats.NumSparseAttempts == 1
				&& SparseCut.Stats.NumFailedAttemptSolves >= InSparse.MaxPlanSolves
				&& SparseCut.Stats.NumFailedAttemptSolves <= InSparse.MaxPlanSolves + PipelineSolveOvershoot);
			AITEST_FALSE("... and no place named", SparseCut.BlockedLocation.IsSet());

			// A bend the lattice plans: a budget above what the call spends plans the same path; a budget of one solve plans nothing.
			FHandBuiltCase Bend(Params);
			MakeHandBuiltBend(Bend);
			FPlanResult Unbudgeted;
			AITEST_TRUE("unbudgeted, the bend plans", PlanHandBuiltCase(Bend, Params, Unbudgeted));
			FNavDrivablePathPlanParams Roomy = Params;
			Roomy.MaxPlanSolves = Unbudgeted.Stats.NumPlanSolves() + 1;
			FPlanResult RoomyResult;
			AITEST_TRUE("a budget above the call's solves plans", PlanHandBuiltCase(Bend, Roomy, RoomyResult));
			AITEST_TRUE("... the unbudgeted path", RoomyResult.Stats.Stage == Unbudgeted.Stats.Stage
				&& FMath::IsNearlyEqual(RoomyResult.ArcPath.GetLength(), Unbudgeted.ArcPath.GetLength(), PipelineLengthTolerance));
			FNavDrivablePathPlanParams Starved = Params;
			Starved.MaxPlanSolves = 1;
			FPlanResult StarvedResult;
			AITEST_FALSE("a budget of one solve: no plan", PlanHandBuiltCase(Bend, Starved, StarvedResult));
			AITEST_TRUE("... the sparse attempt ran out and the dense one never ran", StarvedResult.Stats.NumSparseAttempts == 1
				&& StarvedResult.Stats.NumFailedAttemptSolves <= Starved.MaxPlanSolves + PipelineSolveOvershoot);
			AITEST_FALSE("... naming no place", StarvedResult.BlockedLocation.IsSet());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineCallSolveBudgetIsSharedByTheAttemptsOfOneCall
		, "System.AI.NavDrivablePath.Pipeline.CallSolveBudgetIsSharedByTheAttemptsOfOneCall");

	struct FNavDrivablePathTest_PipelineCallTimeEndsTheCallOnceItsFloorOfSolvesIsSpent : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The narrow U-turn: every attempt searches to its end. A call time far below a solve's ends the call at its floor of solves, which
			// keeps the test from racing the clock.
			const FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Street(Params);
			MakeHandBuiltNarrowUTurn(Street);
			FPlanResult Free;
			AITEST_FALSE("no time limit: no plan", PlanHandBuiltCase(Street, Params, Free));
			AITEST_TRUE("... no deadline, and the time never spent", Free.Stats.PlanDeadlineSeconds == 0. && !Free.Stats.bPlanTimeSpent);
			AITEST_TRUE("... after more solves than the floor", Free.Stats.NumFailedAttemptSolves > PipelinePlanTimeMinSolves + PipelineSolveOvershoot);

			FNavDrivablePathPlanParams Timed = Params;
			Timed.MaxPlanMilliseconds = PipelineTinyPlanMilliseconds;
			Timed.PlanTimeMinSolves = PipelinePlanTimeMinSolves;
			FPlanResult TimedResult;
			AITEST_FALSE("a call time below a solve's: no plan", PlanHandBuiltCase(Street, Timed, TimedResult));
			AITEST_TRUE("... with a deadline, its time spent", TimedResult.Stats.PlanDeadlineSeconds > 0. && TimedResult.Stats.bPlanTimeSpent);
			AITEST_INFO(FString::Printf(TEXT("%d solves with the call time spent, %d free"), TimedResult.Stats.NumFailedAttemptSolves, Free.Stats.NumFailedAttemptSolves));
			AITEST_TRUE("... after its floor of solves and no more than a solve past it, the dense attempt skipped"
				, TimedResult.Stats.NumFailedAttemptSolves >= PipelinePlanTimeMinSolves
					&& TimedResult.Stats.NumFailedAttemptSolves <= PipelinePlanTimeMinSolves + PipelineSolveOvershoot);
			AITEST_FALSE("... naming no place, as a call out of budget", TimedResult.BlockedLocation.IsSet());

			// A floor above what the call spends never looks at the clock, however short the time; a time the call never reaches changes nothing.
			FNavDrivablePathPlanParams HighFloor = Timed;
			HighFloor.PlanTimeMinSolves = Free.Stats.NumFailedAttemptSolves + 1;
			FPlanResult HighFloorResult;
			AITEST_FALSE("a floor above the call's solves: the same failure", PlanHandBuiltCase(Street, HighFloor, HighFloorResult));
			AITEST_TRUE("... after the same solves, the time not spent", HighFloorResult.Stats.NumFailedAttemptSolves == Free.Stats.NumFailedAttemptSolves
				&& !HighFloorResult.Stats.bPlanTimeSpent);
			FNavDrivablePathPlanParams Roomy = Params;
			Roomy.MaxPlanMilliseconds = PipelineRoomyPlanMilliseconds;
			FPlanResult RoomyResult;
			AITEST_FALSE("a minute: the same failure", PlanHandBuiltCase(Street, Roomy, RoomyResult));
			AITEST_TRUE("... after the same solves, the time not spent", RoomyResult.Stats.NumFailedAttemptSolves == Free.Stats.NumFailedAttemptSolves
				&& !RoomyResult.Stats.bPlanTimeSpent);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineCallTimeEndsTheCallOnceItsFloorOfSolvesIsSpent
		, "System.AI.NavDrivablePath.Pipeline.CallTimeEndsTheCallOnceItsFloorOfSolvesIsSpent");

	struct FNavDrivablePathTest_PipelineChainLoopCheckFailsAPathThatCirclesPastItsEndsNeed : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A goal one radius behind the start, facing the same way, in an open box: every path to it circles once.
			FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Behind(Params);
			const FVector Box[4] = { FVector(0., 0., 0.), FVector(8000., 0., 0.), FVector(8000., 4000., 0.), FVector(0., 4000., 0.) };
			Behind.FreeSpace.AddPoly(Box);
			Behind.Start = FDirectedLocation2D(FVector2D(4000., 2000.), 0.);
			Behind.Goal = FDirectedLocation2D(FVector2D(4000. - Params.MinTurnRadius, 2000.), 0.);
			Behind.Route = { Behind.Start.Location, Behind.Goal.Location };
			int32 LatticeLoopChains = 0;
			for (const bool bCornerArcs : { false, true })
			{
				Params.bCornerArcFirstAttempt = bCornerArcs;
				AITEST_INFO(bCornerArcs ? TEXT("the corner arcs first") : TEXT("the lattice alone"));
				FPlanResult Open;
				AITEST_TRUE("with the check off, a circle plans", PlanHandBuiltCase(Behind, Params, Open));
				AITEST_TRUE("... the corner arcs' when they run first", !bCornerArcs || Open.Stats.Stage == ENavDrivablePathPlanStage::CornerArcs);
				const double ExtraTurn = Open.ArcPath.GetExtraTurn(Behind.Goal.GetHeadingInRadians());
				AITEST_INFO(FString::Printf(TEXT("the circle turns %.1f degrees past its ends' need"), FMath::RadiansToDegrees(ExtraTurn)));
				AITEST_TRUE("... turning past the check's limit", ExtraTurn > FMath::DegreesToRadians(static_cast<double>(PipelineMaxChainExtraTurnInDegrees)));
				AITEST_EQUAL("... and counting no loop", Open.Stats.NumLoopChains, 0);

				FNavDrivablePathPlanParams Checked = Params;
				Checked.MaxChainExtraTurnInDegrees = PipelineMaxChainExtraTurnInDegrees;
				FPlanResult Rejected;
				AITEST_FALSE("with the check on, no attempt plans the circle", PlanHandBuiltCase(Behind, Checked, Rejected));
				AITEST_FALSE("... naming no place", Rejected.BlockedLocation.IsSet());
				if (bCornerArcs)
				{
					AITEST_EQUAL("... the corner arcs' circle counted as one more loop than the lattice's", Rejected.Stats.NumLoopChains, LatticeLoopChains + 1);
				}
				else
				{
					LatticeLoopChains = Rejected.Stats.NumLoopChains;
					AITEST_TRUE("... each lattice circle counted as a loop", LatticeLoopChains >= 1);
				}
			}

			// A bend's path turns no more than its ends need, so the check keeps it.
			Params.bCornerArcFirstAttempt = false;
			FHandBuiltCase Bend(Params);
			MakeHandBuiltBend(Bend);
			FPlanResult Unchecked;
			AITEST_TRUE("the bend plans with the check off", PlanHandBuiltCase(Bend, Params, Unchecked));
			FNavDrivablePathPlanParams Checked = Params;
			Checked.MaxChainExtraTurnInDegrees = PipelineMaxChainExtraTurnInDegrees;
			FPlanResult CheckedResult;
			AITEST_TRUE("... and the same path with it on", PlanHandBuiltCase(Bend, Checked, CheckedResult)
				&& FMath::IsNearlyEqual(CheckedResult.ArcPath.GetLength(), Unchecked.ArcPath.GetLength(), PipelineLengthTolerance));
			AITEST_EQUAL("... counting no loop", CheckedResult.Stats.NumLoopChains, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineChainLoopCheckFailsAPathThatCirclesPastItsEndsNeed
		, "System.AI.NavDrivablePath.Pipeline.ChainLoopCheckFailsAPathThatCirclesPastItsEndsNeed");

	struct FNavDrivablePathTest_PipelineChainLoopCheckKeepsARouteRoundABlock : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A street round a block, built as four non-overlapping strips; the route turns right at each of the four corners to a goal 10 m
			// behind the start, facing the same way. The street is too narrow to turn round in, so every path drives round the block and
			// follows the route's own 360 degrees, which the check does not count.
			FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Block(Params);
			constexpr double Outer = 6000.;
			constexpr double Width = PipelineBlockStreetWidthInCm;
			constexpr double Middle = 0.5 * Width;
			AddRectangle(Block.FreeSpace, 0., 0., Outer - Width, Width);
			AddRectangle(Block.FreeSpace, Outer - Width, 0., Outer, Outer - Width);
			AddRectangle(Block.FreeSpace, Width, Outer - Width, Outer, Outer);
			AddRectangle(Block.FreeSpace, 0., Width, Width, Outer);
			Block.Start = FDirectedLocation2D(FVector2D(3000., Middle), 0.);
			Block.Goal = FDirectedLocation2D(FVector2D(2000., Middle), 0.);
			Block.Route = { Block.Start.Location, FVector2D(Outer - Middle, Middle), FVector2D(Outer - Middle, Outer - Middle), FVector2D(Middle, Outer - Middle)
				, FVector2D(Middle, Middle), Block.Goal.Location };
			for (const bool bCornerArcs : { false, true })
			{
				Params.bCornerArcFirstAttempt = bCornerArcs;
				AITEST_INFO(bCornerArcs ? TEXT("the corner arcs first") : TEXT("the lattice alone"));
				FPlanResult Unchecked;
				AITEST_TRUE("with the check off, the drive round the block plans", PlanHandBuiltCase(Block, Params, Unchecked));
				const double EndsExtraTurn = Unchecked.ArcPath.GetExtraTurn(Block.Goal.GetHeadingInRadians());
				const FArcPath::FTurnAlongRoute Along = Unchecked.ArcPath.GetTurnAlongRoute(Block.Route, Block.Goal.GetHeadingInRadians());
				AITEST_INFO(FString::Printf(TEXT("a %.0f cm path: from its ends alone it turns %.1f degrees extra; against its route %.1f, over a span of %.1f")
					, Unchecked.ArcPath.GetLength(), FMath::RadiansToDegrees(EndsExtraTurn), FMath::RadiansToDegrees(Along.GetExtraTurn())
					, FMath::RadiansToDegrees(Along.HeadingSpan)));
				AITEST_TRUE("... round the block, longer than the three sides it must drive", Unchecked.ArcPath.GetLength() > 3. * (Outer - Width));
				AITEST_TRUE("... turning past the check's limit from its ends alone", EndsExtraTurn > FMath::DegreesToRadians(static_cast<double>(PipelineMaxChainExtraTurnInDegrees)));

				FNavDrivablePathPlanParams Checked = Params;
				Checked.MaxChainExtraTurnInDegrees = PipelineMaxChainExtraTurnInDegrees;
				FPlanResult CheckedResult;
				AITEST_TRUE("with the check on, the same path plans", PlanHandBuiltCase(Block, Checked, CheckedResult)
					&& ArePipelineTestPathsEqual(CheckedResult.ArcPath, Unchecked.ArcPath));
				AITEST_EQUAL("... counting no loop", CheckedResult.Stats.NumLoopChains, 0);
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineChainLoopCheckKeepsARouteRoundABlock
		, "System.AI.NavDrivablePath.Pipeline.ChainLoopCheckKeepsARouteRoundABlock");

	struct FNavDrivablePathTest_PipelineNewLimitsAtTheirDefaultsPlanAsBefore : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Defaults;
			AITEST_TRUE("the call budgets are off by default", Defaults.MaxPlanSolves == 0 && Defaults.MaxPlanMilliseconds == 0.f && Defaults.PlanTimeMinSolves == 0);
			AITEST_TRUE("... so are the word limits and the chain check"
				, Defaults.MaxWordNetTurnInDegrees == 0.f && Defaults.MaxWordArcTurnInDegrees == 0.f && Defaults.MaxChainExtraTurnInDegrees == 0.f);
			AITEST_EQUAL("... and the start stations sample as any other", Defaults.StartStationPositions, 0);
			AITEST_TRUE("off, the budget leaves every attempt MaxSolves and is never spent"
				, Defaults.GetAttemptMaxSolves(TNumericLimits<int32>::Max() / 2) == Defaults.MaxSolves && !Defaults.IsPlanSolveBudgetSpent(TNumericLimits<int32>::Max()));
			FNavDrivablePathPlanStats Stats;
			AITEST_FALSE("... the call time never spent", Defaults.IsPlanTimeSpent(Stats, TNumericLimits<int32>::Max()));
			AITEST_FALSE("... and no chain a loop", Defaults.IsLoopChain(UE_DOUBLE_TWO_PI * 2., UE_DOUBLE_TWO_PI * 2.));

			// Every preset map plans the same with the limits off as with limits no plan reaches, on the lattice and with the corner arcs first;
			// the suite's other tests hold the limits-off plans to what they were before the limits.
			for (const Maps::FNamedMap& NamedMap : Maps::NamedMaps)
			{
				FTestScenario Scenario;
				AITEST_TRUE("a corridor exists", TryBuildScenario(NamedMap.Make(), Maps::AgentRadiusInCells, nullptr, Scenario));
				for (const bool bCornerArcs : { false, true })
				{
					const FNavDrivablePathPlanParams Off = bCornerArcs ? MakeCornerArcParams(Maps::TurnRadiusInCells) : MakeCellUnitParams(Maps::TurnRadiusInCells);
					FNavDrivablePathPlanParams Unbound = Off;
					Unbound.MaxPlanSolves = PipelineUnboundPlanSolves;
					Unbound.MaxPlanMilliseconds = PipelineUnboundPlanMilliseconds;
					Unbound.MaxWordNetTurnInDegrees = PipelineUnboundWordTurnInDegrees;
					Unbound.MaxWordArcTurnInDegrees = PipelineUnboundWordTurnInDegrees;
					const FPlanOutcome OffOutcome = PlanAlongRoute(Scenario, Off);
					const FPlanOutcome UnboundOutcome = PlanAlongRoute(Scenario, Unbound);
					const FNavDrivablePathPlanStats& OffStats = OffOutcome.Result.Stats;
					const FNavDrivablePathPlanStats& UnboundStats = UnboundOutcome.Result.Stats;
					AITEST_INFO(FString::Printf(TEXT("%ls%ls: planned %d, %d solves"), NamedMap.Name, bCornerArcs ? TEXT(", corner arcs first") : TEXT("")
						, OffOutcome.bPlanned ? 1 : 0, OffStats.NumPlanSolves()));
					AITEST_TRUE("the same outcome and stage", OffOutcome.bPlanned == UnboundOutcome.bPlanned && OffStats.Stage == UnboundStats.Stage);
					AITEST_TRUE("... the same path, primitive for primitive", ArePipelineTestPathsEqual(OffOutcome.Result.ArcPath, UnboundOutcome.Result.ArcPath));
					AITEST_TRUE("... after the same solves", OffStats.NumSolves == UnboundStats.NumSolves && OffStats.NumShortcutSolves == UnboundStats.NumShortcutSolves
						&& OffStats.NumRefineSolves == UnboundStats.NumRefineSolves && OffStats.NumFailedAttemptSolves == UnboundStats.NumFailedAttemptSolves
						&& OffStats.NumSparseAttempts == UnboundStats.NumSparseAttempts);
					AITEST_TRUE("... naming the same blocked place", OffOutcome.Result.BlockedLocation.IsSet() == UnboundOutcome.Result.BlockedLocation.IsSet()
						&& (!OffOutcome.Result.BlockedLocation.IsSet()
							|| OffOutcome.Result.BlockedLocation->Equals(UnboundOutcome.Result.BlockedLocation.GetValue(), PipelineDistanceTolerance)));
					AITEST_TRUE("... with no loop counted and the time never spent", OffStats.NumLoopChains == 0 && OffStats.NumWordLoopChains == 0
						&& UnboundStats.NumLoopChains == 0 && UnboundStats.NumWordLoopChains == 0 && !OffStats.bPlanTimeSpent && !UnboundStats.bPlanTimeSpent);
					AITEST_TRUE("... and no deadline when the time is off", OffStats.PlanDeadlineSeconds == 0.);
				}
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_PipelineNewLimitsAtTheirDefaultsPlanAsBefore
		, "System.AI.NavDrivablePath.Pipeline.NewLimitsAtTheirDefaultsPlanAsBefore");
}
