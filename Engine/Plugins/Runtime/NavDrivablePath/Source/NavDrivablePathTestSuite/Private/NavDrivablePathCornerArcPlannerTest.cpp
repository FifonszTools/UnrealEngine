// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathCornerArcPlanner.h"
#include "NavDrivablePathFreeSpace.h"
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
		/** Slack under the turning radius an arc may show from rounding. */
		constexpr double RadiusTolerance = 1e-9;

		/** Slack of a path length compared with the route's. */
		constexpr double CornerArcLengthTolerance = 1e-9;

		/** Fraction of the radius a corner's circle may shrink to when shrinking is allowed. */
		constexpr float CornerArcHalfRadiusFraction = 0.5f;

		/** Arcs one corner may produce: one at the corner and at most one at each end. */
		constexpr int32 CornerArcMaxArcsForOneCorner = 3;

		/** Returns the smallest arc radius of the path; TNumericLimits<double>::Max() for straights alone. */
		double GetMinArcRadius(const FArcPath& Path)
		{
			double Min = TNumericLimits<double>::Max();
			for (const FArcPath::FPrimitive& Primitive : Path.Primitives)
			{
				if (Primitive.Type != EArcPathPrimitive::Straight)
				{
					Min = FMath::Min(Min, Primitive.Radius);
				}
			}

			return Min;
		}

		/** Adds two rectangles that meet at a right angle, 20 wide, around the corner at (50, 10). */
		void MakeLFreeSpace(FPolygonFreeSpace& OutFreeSpace)
		{
			AddRectangle(OutFreeSpace, 0., 0., 60., 20.);
			AddRectangle(OutFreeSpace, 40., 0., 60., 80.);
		}
	}

	struct FNavDrivablePathTest_CornerArcPlannerStraightRouteIsOneStraight : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Params);
			AddRectangle(FreeSpace, 0., 0., 100., 20.);
			const FVector2D Route[] = { FVector2D(10., 10.), FVector2D(90., 10.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[1], 0.);
			FCornerArcPlanner Planner(FreeSpace, Params);
			FArcPath Path;
			AITEST_TRUE("the route plans", Planner.Plan(Route, Start, Goal, Path));
			AITEST_EQUAL("one primitive", Path.Primitives.Num(), 1);
			AITEST_TRUE("it is a straight", Path.Primitives[0].Type == EArcPathPrimitive::Straight);
			AITEST_TRUE("of the route's length"
				, FMath::IsNearlyEqual(Path.GetLength(), FVector2D::Distance(Route[0], Route[1]), CornerArcLengthTolerance));
			AITEST_TRUE("from the start to the goal", IsContinuous(Path, Start, Goal));
			AITEST_EQUAL("no corner", Planner.GetStats().NumCorners, 0);
			AITEST_EQUAL("one round", Planner.GetStats().NumRounds, 1);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerStraightRouteIsOneStraight
		, "System.AI.NavDrivablePath.CornerArcPlanner.StraightRouteIsOneStraight");

	struct FNavDrivablePathTest_CornerArcPlannerOneCornerTurnsOnACircleOfTheRadius : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Params);
			MakeLFreeSpace(FreeSpace);
			const FVector2D Route[] = { FVector2D(10., 10.), FVector2D(50., 10.), FVector2D(50., 70.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[2], UE_DOUBLE_HALF_PI);
			FCornerArcPlanner Planner(FreeSpace, Params);
			FArcPath Path;
			AITEST_TRUE("the route plans", Planner.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("from the start to the goal", IsContinuous(Path, Start, Goal));
			AITEST_TRUE("inside the free space", FreeSpace.IsArcPathInside(Path));
			AITEST_TRUE("no arc is under the radius", FMath::IsNearlyEqual(GetMinArcRadius(Path), Maps::TurnRadiusInCells, RadiusTolerance));
			int32 NumArcs = 0;
			for (const FArcPath::FPrimitive& Primitive : Path.Primitives)
			{
				NumArcs += Primitive.Type != EArcPathPrimitive::Straight ? 1 : 0;
			}

			// The corner circle sits R less a margin from the vertex, so the tangents to it tilt and the end circles turn a little as well.
			AITEST_TRUE("an arc at the corner, at most two more at the ends", NumArcs >= 1 && NumArcs <= CornerArcMaxArcsForOneCorner);
			const FCornerArcPlanner::FStats& Stats = Planner.GetStats();
			AITEST_EQUAL("one corner", Stats.NumCorners, 1);
			AITEST_EQUAL("no repair", Stats.NumRounds, 1);
			AITEST_EQUAL("no corner dropped", Stats.NumCornersDropped, 0);
			AITEST_EQUAL("no Dubins join", Stats.NumJoins, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerOneCornerTurnsOnACircleOfTheRadius
		, "System.AI.NavDrivablePath.CornerArcPlanner.OneCornerTurnsOnACircleOfTheRadius");

	/**
	 * Runs a corridor too narrow for the corner arc at the radius, with the route down its middle. With shrinking forbidden the plan ends at
	 * the radius floor; allowed down to a half, it plans.
	 */
	struct FNavDrivablePathTest_CornerArcPlannerTightCornerShrinksWhenAllowedAndFailsAtTheFloorOtherwise : FAITestBase
	{
		virtual bool InstantTest() override
		{
			constexpr double HalfWidth = 1.2;
			const FVector2D Route[] = { FVector2D(10., HalfWidth), FVector2D(60. - HalfWidth, HalfWidth), FVector2D(60. - HalfWidth, 70.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[2], UE_DOUBLE_HALF_PI);

			const FNavDrivablePathPlanParams Unshrunk = MakeCornerArcParams(Maps::TurnRadiusInCells, 1.f);
			FPolygonFreeSpace FreeSpace(Unshrunk);
			AddRectangle(FreeSpace, 0., 0., 60., 2. * HalfWidth);
			AddRectangle(FreeSpace, 60. - 2. * HalfWidth, 0., 60., 80.);
			FArcPath Path;
			{
				FCornerArcPlanner Planner(FreeSpace, Unshrunk);
				AITEST_FALSE("the corner does not fit at the radius", Planner.Plan(Route, Start, Goal, Path));
				AITEST_TRUE("a chain left the free space", Planner.GetStats().NumContainmentFailures > 0);
				AITEST_EQUAL("the first shrink ended the run", Planner.GetStats().NumRadiusFloorFailures, 1);
			}

			const FNavDrivablePathPlanParams Shrunk = MakeCornerArcParams(Maps::TurnRadiusInCells, CornerArcHalfRadiusFraction);
			FCornerArcPlanner Planner(FreeSpace, Shrunk);
			AITEST_TRUE("the corner fits once shrunk", Planner.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("from the start to the goal", IsContinuous(Path, Start, Goal));
			AITEST_TRUE("inside the free space", FreeSpace.IsArcPathInside(Path));
			AITEST_TRUE("the tightest arc keeps the shrunk radius"
				, GetMinArcRadius(Path) >= Maps::TurnRadiusInCells * CornerArcHalfRadiusFraction - RadiusTolerance);
			AITEST_TRUE("and is under the radius", GetMinArcRadius(Path) < Maps::TurnRadiusInCells);
			AITEST_TRUE("after more than one round", Planner.GetStats().NumRounds > 1);
			AITEST_EQUAL("without reaching the floor", Planner.GetStats().NumRadiusFloorFailures, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerTightCornerShrinksWhenAllowedAndFailsAtTheFloorOtherwise
		, "System.AI.NavDrivablePath.CornerArcPlanner.TightCornerShrinksWhenAllowedAndFailsAtTheFloorOtherwise");

	/**
	 * Runs the narrow L corridor at widths where the corner fits at the half radius alone, and where it fits nowhere: the shrink steps
	 * from 6 are 4.5, 3.375 and then the floor, 3, which is tried before the run ends.
	 */
	struct FNavDrivablePathTest_CornerArcPlannerShrinkTriesTheFloorBeforeGivingUp : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The outer walls bound the corner circle: a corridor of half-width W fits a radius up to about 3.41 W - 0.15.
			constexpr double HalfWidthFittingTheFloorAlone = 0.97;
			constexpr double HalfWidthFittingNothing = 0.85;
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells, CornerArcHalfRadiusFraction);
			const auto PlanCorridor = [&Params](const double HalfWidth, FArcPath& OutPath, FCornerArcPlanner::FStats& OutStats)
			{
				const FVector2D Route[] = { FVector2D(10., HalfWidth), FVector2D(60. - HalfWidth, HalfWidth), FVector2D(60. - HalfWidth, 70.) };
				FPolygonFreeSpace FreeSpace(Params);
				AddRectangle(FreeSpace, 0., 0., 60., 2. * HalfWidth);
				AddRectangle(FreeSpace, 60. - 2. * HalfWidth, 0., 60., 80.);
				FCornerArcPlanner Planner(FreeSpace, Params);
				const FDirectedLocation2D Start(Route[0], 0.);
				const FDirectedLocation2D Goal(Route[2], UE_DOUBLE_HALF_PI);
				const bool bPlanned = Planner.Plan(Route, Start, Goal, OutPath);
				OutStats = Planner.GetStats();
				return bPlanned;
			};

			FArcPath Path;
			FCornerArcPlanner::FStats Stats;
			AITEST_TRUE("a corridor only the half radius fits plans", PlanCorridor(HalfWidthFittingTheFloorAlone, Path, Stats));
			AITEST_TRUE("on a circle of the half radius"
				, FMath::IsNearlyEqual(GetMinArcRadius(Path), Maps::TurnRadiusInCells * CornerArcHalfRadiusFraction, RadiusTolerance));
			AITEST_EQUAL("without a floor failure", Stats.NumRadiusFloorFailures, 0);
			AITEST_FALSE("a narrower corridor does not plan", PlanCorridor(HalfWidthFittingNothing, Path, Stats));
			AITEST_EQUAL("and the floor ended its run", Stats.NumRadiusFloorFailures, 1);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerShrinkTriesTheFloorBeforeGivingUp
		, "System.AI.NavDrivablePath.CornerArcPlanner.ShrinkTriesTheFloorBeforeGivingUp");

	/** Two opposite corners whose circles sit under two radii apart, too near for an internal tangent, so a Dubins word joins them. */
	struct FNavDrivablePathTest_CornerArcPlannerCirclesWithoutATangentAreJoinedByADubinsWord : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Params);
			AddRectangle(FreeSpace, 0., 0., 200., 100.);
			const FVector2D Route[] = { FVector2D(20., 50.), FVector2D(80., 50.), FVector2D(83., 53.), FVector2D(160., 53.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[3], 0.);
			FCornerArcPlanner Planner(FreeSpace, Params);
			FArcPath Path;
			AITEST_TRUE("the route plans", Planner.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("from the start to the goal", IsContinuous(Path, Start, Goal));
			AITEST_TRUE("inside the free space", FreeSpace.IsArcPathInside(Path));
			AITEST_TRUE("every arc keeps the radius", GetMinArcRadius(Path) >= Maps::TurnRadiusInCells - RadiusTolerance);
			const FCornerArcPlanner::FStats& Stats = Planner.GetStats();
			AITEST_EQUAL("two corners", Stats.NumCorners, 2);
			AITEST_TRUE("a Dubins word joined the circles", Stats.NumJoins > 0);
			AITEST_TRUE("after at least one search", Stats.NumSolves >= Stats.NumJoins);
			AITEST_EQUAL("no corner dropped", Stats.NumCornersDropped, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerCirclesWithoutATangentAreJoinedByADubinsWord
		, "System.AI.NavDrivablePath.CornerArcPlanner.CirclesWithoutATangentAreJoinedByADubinsWord");

	struct FNavDrivablePathTest_CornerArcPlannerPlannerRunsTheCornerArcsBeforeTheLattice : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeOpenRoom(), Maps::AgentRadiusInCells, nullptr, Scenario));
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			const FPlanOutcome CornerArcs = PlanAlongRoute(Scenario, Params);
			AITEST_TRUE("the open room plans", CornerArcs.bPlanned);
			const FNavDrivablePathPlanStats& Stats = CornerArcs.Result.Stats;
			AITEST_TRUE("by the corner arcs", Stats.Stage == ENavDrivablePathPlanStage::CornerArcs);
			AITEST_EQUAL("no lattice ran", Stats.NumExpansions, 0);
			AITEST_EQUAL("no station was placed", Stats.NumStations, 0);
			AITEST_TRUE("the polygons of the corner arcs' free space are recorded", !CornerArcs.Result.FreeSpacePolys.IsEmpty());
			AITEST_TRUE("the path runs from start to goal", IsContinuous(CornerArcs.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh", IsPathInsideMesh(Scenario.Mesh, CornerArcs.Result.ArcPath, SampleStepInCells, InsideTolerance));
			AITEST_TRUE("every arc keeps the radius in the open"
				, GetMinArcRadius(CornerArcs.Result.ArcPath) >= Maps::TurnRadiusInCells - RadiusTolerance);
			AITEST_TRUE("the debug geometry carries the route", CornerArcs.Debug.Route.Num() == Scenario.Route.Num());
			AITEST_TRUE("and no stations", CornerArcs.Debug.Stations.IsEmpty());

			FNavDrivablePathPlanParams Off = Params;
			Off.bCornerArcFirstAttempt = false;
			const FPlanOutcome Lattice = PlanAlongRoute(Scenario, Off);
			AITEST_TRUE("the lattice plans it too", Lattice.bPlanned);
			AITEST_TRUE("by a lattice", IsLatticeStage(Lattice.Result.Stats.Stage));
			AITEST_TRUE("the lattice expanded junctions", Lattice.Result.Stats.NumExpansions > 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerPlannerRunsTheCornerArcsBeforeTheLattice
		, "System.AI.NavDrivablePath.CornerArcPlanner.PlannerRunsTheCornerArcsBeforeTheLattice");

	/** The hairpin is too narrow at Maps::TurnRadiusInCells, so the lattice retries on the detour; the corner arcs must not move where it ends. */
	struct FNavDrivablePathTest_CornerArcPlannerPlannerFallsBackToTheLatticeAndItsRetries : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeHairpinTrap(), Maps::AgentRadiusInCells, nullptr, Scenario));
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			FRetryPlanOutcome Outcome;
			PlanWithRetries(Scenario, Params, Outcome);
			AITEST_TRUE("the plan finds a path", Outcome.Last.bPlanned);
			AITEST_TRUE("the path runs from start to goal", IsContinuous(Outcome.Last.Result.ArcPath, Scenario.Start, Scenario.Goal));
			AITEST_TRUE("the path stays on the mesh"
				, IsPathInsideMesh(Scenario.Mesh, Outcome.Last.Result.ArcPath, SampleStepInCells, InsideTolerance));
			AITEST_TRUE("every arc keeps the radius", GetMinArcRadius(Outcome.Last.Result.ArcPath) >= Maps::TurnRadiusInCells - RadiusTolerance);
			bool bAnyLattice = false;
			for (const FPlanResult& Result : Outcome.AttemptResults)
			{
				bAnyLattice |= Result.Stats.NumExpansions > 0 || Result.Stats.NumCornerRejections > 0;
			}

			AITEST_TRUE("the lattice ran on some corridor", bAnyLattice);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerPlannerFallsBackToTheLatticeAndItsRetries
		, "System.AI.NavDrivablePath.CornerArcPlanner.PlannerFallsBackToTheLatticeAndItsRetries");

	/** Every preset map's own pair, planned with the corner arcs first: every result keeps the radius and stays on the mesh. */
	struct FNavDrivablePathTest_CornerArcPlannerPresetMapResultsKeepTheRadiusAndStayOnTheMesh : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			int32 NumByCornerArcs = 0;
			for (const Maps::FNamedMap& Map : Maps::NamedMaps)
			{
				FTestScenario Scenario;
				AITEST_TRUE(FString::Printf(TEXT("%s has a corridor"), Map.Name)
					, TryBuildScenario(Map.Make(), Maps::AgentRadiusInCells, nullptr, Scenario));
				FRetryPlanOutcome Outcome;
				PlanWithRetries(Scenario, Params, Outcome);
				AITEST_TRUE(FString::Printf(TEXT("%s plans"), Map.Name), Outcome.Last.bPlanned);
				const FArcPath& Path = Outcome.Last.Result.ArcPath;
				AITEST_TRUE("the path runs from start to goal", IsContinuous(Path, Scenario.Start, Scenario.Goal));
				AITEST_TRUE("the path stays on the mesh", IsPathInsideMesh(Scenario.Mesh, Path, SampleStepInCells, InsideTolerance));
				AITEST_TRUE("every arc keeps the radius", GetMinArcRadius(Path) >= Maps::TurnRadiusInCells - RadiusTolerance);
				if (Outcome.Last.Result.Stats.Stage == ENavDrivablePathPlanStage::CornerArcs)
				{
					++NumByCornerArcs;
					AITEST_EQUAL("a corner-arc result ran no lattice", Outcome.Last.Result.Stats.NumExpansions, 0);
				}
			}

			AITEST_TRUE("the corner arcs planned at least one map", NumByCornerArcs > 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerPresetMapResultsKeepTheRadiusAndStayOnTheMesh
		, "System.AI.NavDrivablePath.CornerArcPlanner.PresetMapResultsKeepTheRadiusAndStayOnTheMesh");

	/** A start facing away from a straight route: its circle turns about a half turn either way, which a net or arc limit below that forbids. */
	struct FNavDrivablePathTest_CornerArcPlannerWordTurnLimitsFailAStartCircleThatTurnsPastThem : FAITestBase
	{
		/** Limits below and above the half turn the start circle sweeps, in degrees. */
		static constexpr float BelowTheTurnInDegrees = 90.f;
		static constexpr float AboveTheTurnInDegrees = 200.f;

		virtual bool InstantTest() override
		{
			FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Params);
			AddRectangle(FreeSpace, 0., 0., 100., 40.);
			const FVector2D Route[] = { FVector2D(30., 20.), FVector2D(90., 20.) };
			const FDirectedLocation2D Start(Route[0], UE_DOUBLE_PI);
			const FDirectedLocation2D Goal(Route[1], 0.);
			FArcPath Path;
			FCornerArcPlanner Open(FreeSpace, Params);
			AITEST_TRUE("unbounded, the turnaround plans", Open.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... from the start to the goal, inside the free space", IsContinuous(Path, Start, Goal) && FreeSpace.IsArcPathInside(Path));
			AITEST_TRUE("... its start circle turning about a half turn", Path.GetLargestHeadingExcursion() > UE_DOUBLE_HALF_PI
				&& Path.GetLargestHeadingExcursion() < FMath::DegreesToRadians(static_cast<double>(AboveTheTurnInDegrees)));
			AITEST_EQUAL("... with no loop failure", Open.GetStats().NumLoopFailures, 0);

			Params.MaxWordNetTurnInDegrees = BelowTheTurnInDegrees;
			FCornerArcPlanner Below(FreeSpace, Params);
			AITEST_FALSE("a limit below the half turn: no chain", Below.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... every chain failed as a loop", Below.GetStats().NumLoopFailures > 0 && Below.GetStats().NumContainmentFailures == 0);

			Params.MaxWordNetTurnInDegrees = AboveTheTurnInDegrees;
			FCornerArcPlanner Above(FreeSpace, Params);
			AITEST_TRUE("a limit above it: the turnaround plans", Above.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... turning no more than it", Path.GetLargestHeadingExcursion() <= FMath::DegreesToRadians(static_cast<double>(AboveTheTurnInDegrees)));

			// The start circle is one arc, so the arc limit bounds it too.
			Params.MaxWordNetTurnInDegrees = 0.f;
			Params.MaxWordArcTurnInDegrees = BelowTheTurnInDegrees;
			FCornerArcPlanner ArcBelow(FreeSpace, Params);
			AITEST_FALSE("an arc limit below the half turn: no chain either", ArcBelow.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... every chain failed as a loop", ArcBelow.GetStats().NumLoopFailures > 0 && ArcBelow.GetStats().NumContainmentFailures == 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerWordTurnLimitsFailAStartCircleThatTurnsPastThem
		, "System.AI.NavDrivablePath.CornerArcPlanner.WordTurnLimitsFailAStartCircleThatTurnsPastThem");

	/**
	 * An L with legs of two radii, the start and goal on them: the end circles' tangents to the corner circle tilt, so even the short way
	 * round each sweeps about 17 degrees at the radius, and about 10 once the corner shrinks to three quarters of it.
	 */
	struct FNavDrivablePathTest_CornerArcPlannerEndCircleLoopShrinksTheCornerNextToIt : FAITestBase
	{
		/** A limit between the two sweeps, in degrees. */
		static constexpr float EndCircleLimitInDegrees = 15.f;

		virtual bool InstantTest() override
		{
			FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells, CornerArcHalfRadiusFraction);
			FPolygonFreeSpace FreeSpace(Params);
			AddRectangle(FreeSpace, 0., 0., 100., 60.);
			const FVector2D Route[] = { FVector2D(38., 30.), FVector2D(50., 30.), FVector2D(50., 42.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[2], UE_DOUBLE_HALF_PI);
			FArcPath Path;
			FCornerArcPlanner Open(FreeSpace, Params);
			AITEST_TRUE("unbounded, the L plans", Open.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... in one round, with no loop", Open.GetStats().NumRounds == 1 && Open.GetStats().NumLoopFailures == 0);

			Params.MaxWordNetTurnInDegrees = EndCircleLimitInDegrees;
			FCornerArcPlanner Bounded(FreeSpace, Params);
			AITEST_TRUE("with the limit between the sweeps, it plans", Bounded.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... from the start to the goal, inside the free space", IsContinuous(Path, Start, Goal) && FreeSpace.IsArcPathInside(Path));
			const FCornerArcPlanner::FStats& Stats = Bounded.GetStats();
			AITEST_TRUE("... after a round whose every chain looped at an end circle", Stats.NumRounds == 2 && Stats.NumLoopFailures >= 4
				&& Stats.NumContainmentFailures == 0 && Stats.NumJoinFailures == 0);
			AITEST_TRUE("... on the shrunk corner", GetMinArcRadius(Path) < Maps::TurnRadiusInCells);
			AITEST_FALSE("... with primitives", Path.Primitives.IsEmpty());
			const double Limit = FMath::DegreesToRadians(static_cast<double>(EndCircleLimitInDegrees));
			for (const FArcPath::FPrimitive* const End : { &Path.Primitives[0], &Path.Primitives.Last() })
			{
				AITEST_TRUE("... each end arc within the limit", End->Type == EArcPathPrimitive::Straight || End->Length / End->Radius <= Limit + RadiusTolerance);
			}

			// With shrinking off the corner is at the floor already, which ends the run.
			Params.CornerArcMinRadiusFraction = 1.f;
			FCornerArcPlanner Unshrunk(FreeSpace, Params);
			AITEST_FALSE("with shrinking off, no chain", Unshrunk.Plan(Route, Start, Goal, Path));
			AITEST_EQUAL("... the corner at the radius floor", Unshrunk.GetStats().NumRadiusFloorFailures, 1);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerEndCircleLoopShrinksTheCornerNextToIt
		, "System.AI.NavDrivablePath.CornerArcPlanner.EndCircleLoopShrinksTheCornerNextToIt");

	/**
	 * The same L with a first leg of six radii: the start circle's tangent to the corner circle barely tilts, so the start sweeps about
	 * 3 degrees, while the goal circle still sweeps about 17 at the radius and about 10 once the corner shrinks. Only the goal circle fails.
	 */
	struct FNavDrivablePathTest_CornerArcPlannerGoalCircleLoopShrinksTheCornerBeforeIt : FAITestBase
	{
		/** A limit between the goal circle's two sweeps and above the start circle's, in degrees. */
		static constexpr float EndCircleLimitInDegrees = 15.f;

		virtual bool InstantTest() override
		{
			FNavDrivablePathPlanParams Params = MakeCornerArcParams(Maps::TurnRadiusInCells, CornerArcHalfRadiusFraction);
			FPolygonFreeSpace FreeSpace(Params);
			AddRectangle(FreeSpace, 0., 0., 100., 60.);
			const FVector2D Route[] = { FVector2D(14., 30.), FVector2D(50., 30.), FVector2D(50., 42.) };
			const FDirectedLocation2D Start(Route[0], 0.);
			const FDirectedLocation2D Goal(Route[2], UE_DOUBLE_HALF_PI);
			const double Limit = FMath::DegreesToRadians(static_cast<double>(EndCircleLimitInDegrees));
			const auto GetSweep = [](const FArcPath::FPrimitive& Primitive)
			{
				return Primitive.Type == EArcPathPrimitive::Straight ? 0. : Primitive.Length / Primitive.Radius;
			};

			FArcPath Path;
			FCornerArcPlanner Open(FreeSpace, Params);
			AITEST_TRUE("unbounded, the L plans", Open.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... in one round, with no loop", Open.GetStats().NumRounds == 1 && Open.GetStats().NumLoopFailures == 0);
			AITEST_FALSE("... with primitives", Path.Primitives.IsEmpty());
			AITEST_INFO(FString::Printf(TEXT("unbounded: the start arc sweeps %.2f degrees, the goal arc %.2f")
				, FMath::RadiansToDegrees(GetSweep(Path.Primitives[0])), FMath::RadiansToDegrees(GetSweep(Path.Primitives.Last()))));
			AITEST_TRUE("... its start arc within the limit and its goal arc past it", GetSweep(Path.Primitives[0]) <= Limit
				&& GetSweep(Path.Primitives.Last()) > Limit);

			Params.MaxWordNetTurnInDegrees = EndCircleLimitInDegrees;
			FCornerArcPlanner Bounded(FreeSpace, Params);
			AITEST_TRUE("with the limit between the goal circle's sweeps, it plans", Bounded.Plan(Route, Start, Goal, Path));
			AITEST_TRUE("... from the start to the goal, inside the free space", IsContinuous(Path, Start, Goal) && FreeSpace.IsArcPathInside(Path));
			const FCornerArcPlanner::FStats& Stats = Bounded.GetStats();
			AITEST_TRUE("... after a round whose every chain looped at an end circle", Stats.NumRounds == 2 && Stats.NumLoopFailures >= 4
				&& Stats.NumContainmentFailures == 0 && Stats.NumJoinFailures == 0);
			AITEST_TRUE("... on the shrunk corner", GetMinArcRadius(Path) < Maps::TurnRadiusInCells);
			AITEST_FALSE("... with primitives", Path.Primitives.IsEmpty());
			for (const FArcPath::FPrimitive* const End : { &Path.Primitives[0], &Path.Primitives.Last() })
			{
				AITEST_TRUE("... each end arc within the limit", GetSweep(*End) <= Limit + RadiusTolerance);
			}

			// With shrinking off the corner is at the floor already, which ends the run.
			Params.CornerArcMinRadiusFraction = 1.f;
			FCornerArcPlanner Unshrunk(FreeSpace, Params);
			AITEST_FALSE("with shrinking off, no chain", Unshrunk.Plan(Route, Start, Goal, Path));
			AITEST_EQUAL("... the corner at the radius floor", Unshrunk.GetStats().NumRadiusFloorFailures, 1);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_CornerArcPlannerGoalCircleLoopShrinksTheCornerBeforeIt
		, "System.AI.NavDrivablePath.CornerArcPlanner.GoalCircleLoopShrinksTheCornerBeforeIt");
}
