// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AI/Navigation/NavigationTypes.h"
#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathDubins.h"
#include "NavDrivablePathFreeSpace.h"
#include "NavDrivablePathPlanner.h"
#include "NavDrivablePathStationLattice.h"
#include "NavDrivablePathTestFragmentation.h"
#include "NavDrivablePathTestGrid.h"
#include "NavDrivablePathTestNavMesh.h"
#include "NavDrivablePathTestScenario.h"
#include "NavDrivablePathTestsCommon.h"
#include "NavDrivablePathTypes.h"

namespace UE::NavDrivablePath::Test
{
	namespace
	{
		/** Containment slack the free spaces these tests build are given, in cell units. */
		constexpr double LatticeTestContainmentToleranceInCells = 1e-6;

		/** Slack of the equality checks on lengths, widths and bounds, in cell units. */
		constexpr double LatticeTestEqualityTolerance = 1e-6;

		/** Rounding slack the ordering checks allow on lengths, locations and angles. */
		constexpr double LatticeTestRoundingSlack = 1e-9;

		/** Station spacing the site-placement checks run at, in cell units. */
		constexpr double LatticeTestSpacingInCells = 3.;

		/** Smallest turn of the route the site placement puts a corner site at. */
		constexpr double LatticeTestCornerAngleInDegrees = 15.;

		/** Solve budget that ends a search before its first chain. */
		constexpr int32 LatticeTestTinySolveBudget = 3;

		/** Edge rules the predecessor test runs the L corridor under. */
		constexpr int32 LatticeTestNumEdgeRuleVariants = 4;

		/** Allows this much slack in the length checks on the shortcut pass, above the millionth of a unit the pass adds to its cost per word. */
		constexpr double LatticeTestShortcutSlack = 1e-4;

		/** Holds the solves the budgeted plan leaves the shortcut pass, fewer than the pass spends on either map of its test. */
		constexpr int32 LatticeTestShortcutSolveBudget = 3;

		/**
		 * Sets the solve budget of the leading-front check, in runs of the blocked start's forward front: the leading front gets two of
		 * them and the forward front needs one.
		 */
		constexpr int32 LatticeTestLeadBudgetInForwardRuns = 4;

		constexpr double RectangleLength = 10.;
		// Keeps a length that is a multiple of RectangleLength from adding a zero-length rectangle.
		constexpr double LengthSlack = 1e-9;

		/** Builds a straight corridor of the given width along X from 0 to Length, as one rectangle per RectangleLength. */
		void MakeStraightCorridor(const double Length, const double Width, FTestNavMesh& OutMesh)
		{
			OutMesh = FTestNavMesh();
			int32 Previous = INDEX_NONE;
			for (double X = 0.; X < Length - LengthSlack; X += RectangleLength)
			{
				const double X1 = FMath::Min(X + RectangleLength, Length);
				const FVector2D Vertices[4] = { FVector2D(X, 0.), FVector2D(X1, 0.), FVector2D(X1, Width), FVector2D(X, Width) };
				const int32 Poly = OutMesh.AddPoly(Vertices);
				if (Previous != INDEX_NONE)
				{
					OutMesh.AddPortal(Previous, Poly, FVector2D(X, 0.), FVector2D(X, Width));
				}

				Previous = Poly;
			}
		}

		/** The one-attempt plan on a free space, with the lattice's stations and blocked location exposed. */
		struct FLatticeOutcome
		{
			EStationLatticePlanResult Result = EStationLatticePlanResult::NoChain;
			bool bPlanned = false;
			FJunctionChain Chain;
			TArray<FStation> Stations;
			TOptional<FVector2D> BlockedLocation;
			TOptional<FEmptiedFront> EmptiedFront;
			FNavDrivablePathPlanStats Stats;
			/** Edges out of the start and into the goal: what a front blocked at its own end solves before it empties. */
			int32 NumStartEdges = 0;
			int32 NumGoalEdges = 0;
		};

		FLatticeOutcome RunLattice(const FPolygonFreeSpace& FreeSpace
			, const TConstArrayView<FVector2D> Route
			, const FDirectedLocation2D& Start
			, const FDirectedLocation2D& Goal
			, const FNavDrivablePathPlanParams& Params
			, const TOptional<FEmptiedFront>& EarlierEmptiedFront = {})
		{
			FLatticeOutcome Outcome;
			TStationLatticePlanner<FPolygonFreeSpace> Planner(FreeSpace, Params, Outcome.Stats);
			Outcome.Result = Planner.Plan(Route, Start, Goal, Outcome.Chain, EarlierEmptiedFront);
			Outcome.bPlanned = Outcome.Result == EStationLatticePlanResult::Planned;
			Outcome.Stations = Planner.GetLattice().GetStations();
			Outcome.BlockedLocation = Planner.GetBlockedLocation();
			Outcome.EmptiedFront = Planner.GetEmptiedFront();
			// A plan rejected before the lattice was reset has no junctions to ask about.
			if (Planner.GetLattice().GetJunctions().Num() > 0)
			{
				Outcome.NumStartEdges = Planner.GetLattice().GetSuccessors(FStationLattice::StartIndex).Num();
				Outcome.NumGoalEdges = Planner.GetLattice().GetPredecessors(FStationLattice::GoalIndex).Num();
			}

			return Outcome;
		}

		/**
		 * Returns the length of the shortest chain from the first of Junctions to the last, over every pair in driving order that one word
		 * inside FreeSpace joins. Junctions holds at least one, and the mesh is flat, where no word is solved again at a larger radius.
		 */
		double FindLeastChainLength(const TConstArrayView<FJunction> Junctions, const FPolygonFreeSpace& FreeSpace, const double Radius)
		{
			TArray<double> LeastLength;
			LeastLength.Init(TNumericLimits<double>::Max(), Junctions.Num());
			LeastLength[0] = 0.;
			FArcPath Word;
			for (int32 From = 0; From < Junctions.Num(); ++From)
			{
				for (int32 To = From + 1; To < Junctions.Num(); ++To)
				{
					const Dubins::FWordSet Words(Junctions[From].Location, Junctions[To].Location, Radius);
					if (Dubins::FindFirstWordInside(Words, FreeSpace, Word))
					{
						LeastLength[To] = FMath::Min(LeastLength[To], LeastLength[From] + Word.GetLength());
					}
				}
			}

			return LeastLength.Last();
		}

		/**
		 * Returns true when Shortcut runs over junctions of Chain in the same order, from the first to the last, and each of its words
		 * joins its two junctions inside Mesh.
		 */
		bool IsShortcutOfChain(const FJunctionChain& Shortcut, const FJunctionChain& Chain, const FTestNavMesh& Mesh)
		{
			if (Shortcut.Junctions.IsEmpty() || Shortcut.Words.Num() != Shortcut.Junctions.Num() - 1)
			{
				return false;
			}

			int32 NextChainIndex = 0;
			for (int32 Index = 0; Index < Shortcut.Junctions.Num(); ++Index)
			{
				const FDirectedLocation2D& Location = Shortcut.Junctions[Index].Location;
				while (NextChainIndex < Chain.Junctions.Num()
					&& !Chain.Junctions[NextChainIndex].Location.Equals(Location, LatticeTestRoundingSlack, LatticeTestRoundingSlack))
				{
					++NextChainIndex;
				}

				// Fails when the chain does not hold the junction after the previous one, or does not start with the first.
				if (NextChainIndex == Chain.Junctions.Num() || (Index == 0 && NextChainIndex != 0))
				{
					return false;
				}

				++NextChainIndex;
				if (Index > 0)
				{
					const FArcPath& Word = Shortcut.Words[Index - 1];
					if (!IsContinuous(Word, Shortcut.Junctions[Index - 1].Location, Location)
						|| !IsPathInsideMesh(Mesh, Word, SampleStepInCells, InsideTolerance))
					{
						return false;
					}
				}
			}

			// The last junction matched the chain's last when no chain junction is left.
			return NextChainIndex == Chain.Junctions.Num();
		}

		/** Word turn limits the hand-built checks plan with, in degrees: no loop, and the arc of a U-turn narrower than the circle. */
		constexpr float LatticeTestMaxWordNetTurnInDegrees = 225.f;
		constexpr float LatticeTestMaxWordArcTurnInDegrees = 270.f;

		/** A word limit no chain of the bend can keep to, in degrees. */
		constexpr float LatticeTestTightWordTurnInDegrees = 10.f;

		/** Caps the Resume calls of a paused search, so a search that never ends fails its test instead of hanging it. */
		constexpr int32 LatticeTestMaxResumes = 100000;

		/** The plan's floor of solves the deadline checks use, fewer than either hand-built search spends. */
		constexpr int32 LatticeTestPlanTimeMinSolves = 5;

		/** Solves one lattice solve call may add past a budget: the solve at the slope-corrected radius. */
		constexpr int32 LatticeTestSolveOvershoot = 2;

		/** Junctions a lattice holds before its first station's: the start and the goal. */
		constexpr int32 LatticeTestNumEndJunctions = FStationLattice::GoalIndex + 1;

		/** A clock time long past, in FPlatformTime::Seconds, which starts far above it. */
		constexpr double LatticeTestPastSeconds = 1.;

		/** True when the chains hold the same junctions, within the rounding slack, and words of the same lengths. */
		bool AreLatticeTestChainsEqual(const FJunctionChain& A, const FJunctionChain& B)
		{
			if (A.Junctions.Num() != B.Junctions.Num() || A.Words.Num() != B.Words.Num())
			{
				return false;
			}

			for (int32 Index = 0; Index < A.Junctions.Num(); ++Index)
			{
				if (!A.Junctions[Index].Location.Equals(B.Junctions[Index].Location, LatticeTestRoundingSlack, LatticeTestRoundingSlack))
				{
					return false;
				}
			}

			for (int32 Index = 0; Index < A.Words.Num(); ++Index)
			{
				if (!FMath::IsNearlyEqual(A.Words[Index].GetLength(), B.Words[Index].GetLength(), LatticeTestRoundingSlack))
				{
					return false;
				}
			}

			return true;
		}

		/** True when no word of Chain turns past Limits: net, or in any one arc. */
		bool AreLatticeTestWordsWithinTurnLimits(const FJunctionChain& Chain, const FWordTurnLimits& Limits)
		{
			for (const FArcPath& Word : Chain.Words)
			{
				double NetTurn = 0.;
				for (const FArcPath::FPrimitive& Primitive : Word.Primitives)
				{
					if (Primitive.Type == EArcPathPrimitive::Straight || Primitive.Radius <= 0.)
					{
						continue;
					}

					const double ArcTurn = Primitive.Length / Primitive.Radius;
					NetTurn += Primitive.Type == EArcPathPrimitive::TurnRight ? ArcTurn : -ArcTurn;
					if (ArcTurn > Limits.MaxArcTurn)
					{
						return false;
					}
				}

				if (FMath::Abs(NetTurn) > Limits.MaxNetTurn)
				{
					return false;
				}
			}

			return true;
		}

		/** True when Location is one the lattice sampled. */
		bool IsLatticeTestJunction(const FStationLattice& Lattice, const FDirectedLocation2D& Location)
		{
			for (const FJunction& Junction : Lattice.GetJunctions())
			{
				if (Junction.Location.Equals(Location, LatticeTestRoundingSlack, LatticeTestRoundingSlack))
				{
					return true;
				}
			}

			return false;
		}

		/** Resumes a search Plan or Resume paused until it ends, counting the pauses; Paused again after LatticeTestMaxResumes calls. */
		EStationLatticePlanResult ResumeLatticeTestSearch(TStationLatticePlanner<FPolygonFreeSpace>& Planner
			, const EStationLatticePlanResult FirstResult
			, FJunctionChain& OutChain
			, int32& OutPauses)
		{
			EStationLatticePlanResult Result = FirstResult;
			OutPauses = 0;
			while (Result == EStationLatticePlanResult::Paused && OutPauses < LatticeTestMaxResumes)
			{
				++OutPauses;
				Result = Planner.Resume(OutChain);
			}

			return Result;
		}

		/** A station across a 12 m wide space at X along a route on the X axis, facing along it, with no wall normal. */
		FStation MakeLatticeTestStationAcross(const double X)
		{
			constexpr double HalfWidth = 600.;
			FStation Station;
			Station.ArcLength = X;
			Station.HeadingInRadians = 0.;
			Station.CrossSection.RouteLocation = FVector2D(X, 0.);
			Station.CrossSection.Left = FVector2D(X, HalfWidth);
			Station.CrossSection.Right = FVector2D(X, -HalfWidth);
			return Station;
		}
	}

	struct FNavDrivablePathTest_StationLatticeStationsSitEverySpacingAndAtTheCorner : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			AITEST_EQUAL("the string-pulled L has one corner", Scenario.Route.Num(), 3);
			const FRouteGeometry Route(Scenario.Route);
			TArray<FStation> Sites;
			FStationLattice::PlaceStationSites(Route, LatticeTestSpacingInCells, FMath::DegreesToRadians(LatticeTestCornerAngleInDegrees), Sites);
			AITEST_TRUE("about one site per spacing", Sites.Num() >= FMath::FloorToInt32(Route.GetLength() / LatticeTestSpacingInCells) - 1);
			const double CornerArcLength = FVector2D::Distance(Scenario.Route[0], Scenario.Route[1]);
			const FStation* const Corner = Sites.FindByPredicate([CornerArcLength](const FStation& Site)
			{
				return FMath::IsNearlyEqual(Site.ArcLength, CornerArcLength, LatticeTestEqualityTolerance);
			});

			AITEST_NOT_NULL("a site sits at the corner of the L", Corner);
			const double InHeading = FMath::Atan2(Route.Directions[0].Y, Route.Directions[0].X);
			const double OutHeading = FMath::Atan2(Route.Directions[1].Y, Route.Directions[1].X);
			const FVector2D Bisector = (Route.Directions[0] + Route.Directions[1]).GetSafeNormal();
			const double BisectorHeading = FMath::Atan2(Bisector.Y, Bisector.X);
			AITEST_TRUE("the corner site heads along the bisector"
				, FMath::Abs(FMath::FindDeltaAngleRadians(Corner->HeadingInRadians, BisectorHeading)) < LatticeTestRoundingSlack);
			AITEST_TRUE("the legs turn by more than the corner angle"
				, FMath::Abs(FMath::FindDeltaAngleRadians(InHeading, OutHeading)) > FMath::DegreesToRadians(LatticeTestCornerAngleInDegrees));
			for (int32 Index = 1; Index < Sites.Num(); ++Index)
			{
				AITEST_TRUE("sites keep at least a quarter spacing apart"
					, Sites[Index].ArcLength - Sites[Index - 1].ArcLength >= 0.25 * LatticeTestSpacingInCells - LatticeTestRoundingSlack);
			}

			// A corner site within a quarter spacing of a plain site replaces it: a spacing that lands a plain site 0.2 before the corner.
			const double MergedSpacing = (CornerArcLength - 0.2) / LatticeTestSpacingInCells;
			TArray<FStation> MergedSites;
			FStationLattice::PlaceStationSites(Route, MergedSpacing, FMath::DegreesToRadians(LatticeTestCornerAngleInDegrees), MergedSites);
			const FStation* const MergedCorner = MergedSites.FindByPredicate([CornerArcLength](const FStation& Site)
			{
				return FMath::IsNearlyEqual(Site.ArcLength, CornerArcLength, LatticeTestEqualityTolerance);
			});

			AITEST_NOT_NULL("the corner site wins the merge", MergedCorner);
			for (int32 Index = 1; Index < MergedSites.Num(); ++Index)
			{
				AITEST_TRUE("the replaced plain site is gone"
					, MergedSites[Index].ArcLength - MergedSites[Index - 1].ArcLength >= 0.25 * MergedSpacing - LatticeTestRoundingSlack);
			}

			// Probed through the planner: a station spans at most the probe range each side of the route.
			const FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			const double MaxStationWidth = 2. * Params.ProbeRangeInRadii * Params.MinTurnRadius;
			FPolygonFreeSpace FreeSpace(Params.GetFreeSpaceBucketSize(), LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Scenario.Mesh, FreeSpace);
			const FLatticeOutcome Outcome = RunLattice(FreeSpace, Scenario.Route, Scenario.Start, Scenario.Goal, Params);
			AITEST_TRUE("the lattice plans", Outcome.bPlanned);
			TArray<FStation> PlannerSites;
			FStationLattice::PlaceStationSites(Route
				, Params.StationSpacingInRadii * Params.MinTurnRadius
				, FMath::DegreesToRadians(LatticeTestCornerAngleInDegrees)
				, PlannerSites);
			AITEST_EQUAL("the planner placed one station per site at its spacing", Outcome.Stations.Num(), PlannerSites.Num());
			for (const FStation& Station : Outcome.Stations)
			{
				AITEST_TRUE("a station spans part of the corridor"
					, Station.GetWidth() > 0. && Station.GetWidth() <= MaxStationWidth + LatticeTestRoundingSlack);
				AITEST_TRUE("its route location is free", FreeSpace.Contains(Station.CrossSection.RouteLocation));
				AITEST_TRUE("its ends are free", FreeSpace.Contains(Station.CrossSection.Left) && FreeSpace.Contains(Station.CrossSection.Right));
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeStationsSitEverySpacingAndAtTheCorner
		, "System.AI.NavDrivablePath.StationLattice.StationsSitEverySpacingAndAtTheCorner");

	struct FNavDrivablePathTest_StationLatticeNearReversalCornerHeadsAlongItsBisector : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The bisector is about 1e-5 long because the legs almost cancel, and FVector2D::GetSafeNormal zeroes a vector that short.
			const FVector2D RoutePoints[3] = { FVector2D::ZeroVector, FVector2D(10., 0.), FVector2D(0., 1e-4) };
			const FRouteGeometry Route(RoutePoints);
			const FVector2D Bisector = Route.Directions[0] + Route.Directions[1];
			AITEST_TRUE("the bisector is under the safe-normal threshold", Bisector.SizeSquared() < UE_DOUBLE_SMALL_NUMBER);
			TArray<FStation> Sites;
			FStationLattice::PlaceStationSites(Route, LatticeTestSpacingInCells, FMath::DegreesToRadians(LatticeTestCornerAngleInDegrees), Sites);
			const FStation* const Corner = Sites.FindByPredicate([](const FStation& Site)
			{
				return FMath::IsNearlyEqual(Site.ArcLength, 10., LatticeTestEqualityTolerance);
			});

			AITEST_NOT_NULL("a site sits at the corner", Corner);
			const double BisectorHeading = FMath::Atan2(Bisector.Y, Bisector.X);
			AITEST_TRUE("the corner site heads along the bisector"
				, FMath::Abs(FMath::FindDeltaAngleRadians(Corner->HeadingInRadians, BisectorHeading)) < LatticeTestRoundingSlack);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeNearReversalCornerHeadsAlongItsBisector
		, "System.AI.NavDrivablePath.StationLattice.NearReversalCornerHeadsAlongItsBisector");

	struct FNavDrivablePathTest_StationLatticeSolvesTheLCorridorOnEveryDecomposition : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Rectangles, then fragments of about 30 and 10 cells: on the polygons the path length must not depend on how the space is cut.
			// The band is cast from the walls the range cut leaves, which the cut moves, so its spread is reported and not bounded.
			const double TargetAreas[3] = { 0., 30., 10. };
			for (const bool bBandFirst : { false, true })
			{
				double MinLength = TNumericLimits<double>::Max();
				double MaxLength = 0.;
				for (const double TargetArea : TargetAreas)
				{
					FFragmentParams Fragments;
					Fragments.TargetArea = TargetArea;
					FTestScenario Scenario;
					AITEST_TRUE("a corridor exists"
						, TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, TargetArea > 0. ? &Fragments : nullptr, Scenario));
					FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
					Params.bBandFirstAttempt = bBandFirst;
					const FPlanOutcome Outcome = PlanAlongRoute(Scenario, Params);
					AITEST_TRUE("the lattice plans", Outcome.bPlanned);
					AITEST_TRUE("by a lattice", IsLatticeStage(Outcome.Result.Stats.Stage));
					AITEST_TRUE("the path runs from start to goal", IsContinuous(Outcome.Result.ArcPath, Scenario.Start, Scenario.Goal));
					AITEST_TRUE("the path stays on the mesh"
						, IsPathInsideMesh(Scenario.Mesh, Outcome.Result.ArcPath, SampleStepInCells, InsideTolerance));
					AITEST_TRUE("no corner was rejected", Outcome.Result.Stats.NumCornerRejections == 0);
					MinLength = FMath::Min(MinLength, Outcome.Result.ArcPath.GetLength());
					MaxLength = FMath::Max(MaxLength, Outcome.Result.ArcPath.GetLength());
				}

				const double Spread = (MaxLength - MinLength) / MinLength;
				AITEST_INFO(FString::Printf(TEXT("%ls: the path length varies by %.1f percent across the decompositions, %.1f to %.1f cells")
					, bBandFirst ? TEXT("band") : TEXT("polygons"), Spread * PercentPerUnit, MinLength, MaxLength));
				if (!bBandFirst)
				{
					AITEST_TRUE("the lengths agree within 5 percent on the polygons", Spread < 0.05);
				}
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeSolvesTheLCorridorOnEveryDecomposition
		, "System.AI.NavDrivablePath.StationLattice.SolvesTheLCorridorOnEveryDecomposition");

	struct FNavDrivablePathTest_StationLatticeIgnoresTheDroppedLayer : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Builds a road 10 wide with a bridge 30 wide over its middle at Z = 300, reachable through the road's adjacency.
			const TArray<TArray<FVector>> Polys =
			{
				{ FVector(0., 0., 0.), FVector(20., 0., 0.), FVector(20., 10., 0.), FVector(0., 10., 0.) }
				, { FVector(20., 0., 0.), FVector(40., 0., 0.), FVector(40., 10., 0.), FVector(20., 10., 0.) }
				, { FVector(40., 0., 0.), FVector(60., 0., 0.), FVector(60., 10., 0.), FVector(40., 10., 0.) }
				, { FVector(25., -10., 300.), FVector(35., -10., 300.), FVector(35., 20., 300.), FVector(25., 20., 300.) }
			};

			const TArray<NavNodeRef> Seeds = { 0, 1, 2 };
			const FVector2D Route[2] = { FVector2D(2., 5.), FVector2D(58., 5.) };
			const auto GetPolyVertices = [&Polys](const NavNodeRef NodeRef, TArray<FVector>& OutVertices)
			{
				OutVertices = Polys[static_cast<int32>(NodeRef)];
				return true;
			};

			const auto GetNeighborPortals = [&Polys](const NavNodeRef NodeRef, TArray<FNavigationPortalEdge>& OutPortals)
			{
				const TArray<NavNodeRef> Neighbors[4] = { { 1 }, { 0, 2, 3 }, { 1 }, { 1 } };
				for (const NavNodeRef Neighbor : Neighbors[NodeRef])
				{
					OutPortals.Add(MakePortalEdgeBetweenPolys(Polys[static_cast<int32>(NodeRef)], Polys[static_cast<int32>(Neighbor)], Neighbor));
				}

				return true;
			};

			FPolygonFreeSpace FreeSpace(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			AITEST_TRUE("the free space builds", FreeSpace.BuildAlongRoute(Seeds, Route, 18., GetPolyVertices, GetNeighborPortals));
			AITEST_EQUAL("the bridge is dropped", FreeSpace.NumPolys(), 3);

			const FDirectedLocation2D Start(FVector2D(2., 5.), 0.);
			const FDirectedLocation2D Goal(FVector2D(58., 5.), 0.);
			const FLatticeOutcome Outcome = RunLattice(FreeSpace, Route, Start, Goal, MakeCellUnitParams(Maps::TurnRadiusInCells));
			AITEST_TRUE("the lattice plans", Outcome.bPlanned);
			AITEST_TRUE("stations were placed", Outcome.Stations.Num() > 0);
			for (const FStation& Station : Outcome.Stations)
			{
				AITEST_TRUE("a station is as wide as the road", FMath::IsNearlyEqual(Station.GetWidth(), 10., LatticeTestEqualityTolerance));
			}

			AITEST_TRUE("the path is the straight line", FMath::IsNearlyEqual(Outcome.Chain.GetLength(), 56., LatticeTestEqualityTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeIgnoresTheDroppedLayer
		, "System.AI.NavDrivablePath.StationLattice.IgnoresTheDroppedLayer");

	struct FNavDrivablePathTest_StationLatticeFailureNamesTheStationNextToTheBlockedEnd : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A goal turned around in a corridor too narrow to turn in has no edge into it, so the backward front's opening run empties after
			// those edges, before the forward front solved anything, and names the last station. The flat mesh costs one solve per edge.
			FTestNavMesh Mesh;
			MakeStraightCorridor(60., 4., Mesh);
			FPolygonFreeSpace FreeSpace(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Mesh, FreeSpace);
			const FVector2D Route[2] = { FVector2D(2., 2.), FVector2D(58., 2.) };
			const FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			const FLatticeOutcome GoalBlocked = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], 0.)
				, FDirectedLocation2D(Route[1], UE_DOUBLE_PI)
				, Params);
			AITEST_FALSE("no path turns around in 4 units", GoalBlocked.bPlanned);
			AITEST_TRUE("the search ran", GoalBlocked.Stats.NumSolves > 0 && GoalBlocked.Stats.NumExpansions > 0);
			AITEST_EQUAL("no corner was rejected", GoalBlocked.Stats.NumCornerRejections, 0);
			AITEST_EQUAL("the backward front alone solved the goal's edges", GoalBlocked.Stats.NumSolves, GoalBlocked.NumGoalEdges);
			AITEST_TRUE("the last station is blocked", GoalBlocked.BlockedLocation.IsSet() && GoalBlocked.Stations.Num() > 0);
			AITEST_TRUE("it is the station before the nearest the backward front reached, which is none"
				, GoalBlocked.BlockedLocation.GetValue().Equals(GoalBlocked.Stations.Last().CrossSection.RouteLocation, LatticeTestRoundingSlack));

			// Mirrors the case above: a start turned around. The backward front's opening run closes one junction, then the forward front advances
			// alone until it empties, well under ForwardSolvesBeforeFrontsTakeTurns, and names the first station.
			const FLatticeOutcome StartBlocked = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], UE_DOUBLE_PI)
				, FDirectedLocation2D(Route[1], 0.)
				, Params);
			AITEST_FALSE("no path turns around at the start either", StartBlocked.bPlanned);
			AITEST_TRUE("the forward front solved every edge out of the start and the opening run at least one"
				, StartBlocked.Stats.NumSolves > StartBlocked.NumStartEdges);
			AITEST_TRUE("the opening run solved at most the goal's edges"
				, StartBlocked.Stats.NumSolves <= StartBlocked.NumStartEdges + StartBlocked.NumGoalEdges);
			AITEST_TRUE("the first station is blocked", StartBlocked.BlockedLocation.IsSet()
				&& StartBlocked.BlockedLocation.GetValue().Equals(StartBlocked.Stations[0].CrossSection.RouteLocation, LatticeTestRoundingSlack));

			// With ForwardSolvesBeforeFrontsTakeTurns at 0 the fronts take turns right after the opening run, which closes its first junction
			// within a few solves, far fewer than the start's edges, so both fronts walk the corridor and the solves about double.
			FNavDrivablePathPlanParams BothFronts = Params;
			BothFronts.ForwardSolvesBeforeFrontsTakeTurns = 0;
			const FLatticeOutcome StartBlockedBothFronts = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], UE_DOUBLE_PI)
				, FDirectedLocation2D(Route[1], 0.)
				, BothFronts);
			AITEST_FALSE("no path turns around at the start with both fronts either", StartBlockedBothFronts.bPlanned);
			AITEST_TRUE("both fronts spend more than the forward front alone", StartBlockedBothFronts.Stats.NumSolves > StartBlocked.Stats.NumSolves);

			// Checks that the front a search emptied leads the next search over the same stations: the forward front empties again before the
			// fronts take turns, so the both-fronts settings cost what the forward front alone cost.
			AITEST_TRUE("the blocked start emptied the forward front before it closed a station"
				, StartBlocked.EmptiedFront.IsSet() && !StartBlocked.EmptiedFront->bBackward
				&& StartBlocked.EmptiedFront->FarthestClosedStation == INDEX_NONE);
			const FLatticeOutcome StartBlockedLedByForward = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], UE_DOUBLE_PI)
				, FDirectedLocation2D(Route[1], 0.)
				, BothFronts
				, StartBlocked.EmptiedFront);
			AITEST_FALSE("no path turns around at the start with a leading front either", StartBlockedLedByForward.bPlanned);
			AITEST_EQUAL("the leading front spends what the forward front alone spent"
				, StartBlockedLedByForward.Stats.NumSolves, StartBlocked.Stats.NumSolves);
			AITEST_TRUE("the first station is still blocked", StartBlockedLedByForward.BlockedLocation.IsSet()
				&& StartBlockedLedByForward.BlockedLocation.GetValue().Equals(StartBlocked.BlockedLocation.GetValue(), LatticeTestRoundingSlack));

			// The same corridor with both ends facing forward plans.
			const FLatticeOutcome Forward = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], 0.)
				, FDirectedLocation2D(Route[1], 0.)
				, Params);
			AITEST_TRUE("the straight drive plans", Forward.bPlanned);
			AITEST_TRUE("the path is the straight line", FMath::IsNearlyEqual(Forward.Chain.GetLength(), 56., LatticeTestEqualityTolerance));
			AITEST_FALSE("nothing is blocked on success", Forward.BlockedLocation.IsSet());
			AITEST_FALSE("a search that found a chain names no emptied front", Forward.EmptiedFront.IsSet());

			// Checks that a hint the opening run already passed changes nothing: the blocked goal's backward front closed no station and
			// the opening run closes one, so the search spends the same solves and returns the same line.
			AITEST_TRUE("the blocked goal emptied the backward front before it closed a station"
				, GoalBlocked.EmptiedFront.IsSet() && GoalBlocked.EmptiedFront->bBackward
				&& GoalBlocked.EmptiedFront->FarthestClosedStation == INDEX_NONE);
			const FLatticeOutcome ForwardLedByBackward = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], 0.)
				, FDirectedLocation2D(Route[1], 0.)
				, Params
				, GoalBlocked.EmptiedFront);
			AITEST_TRUE("the straight drive plans with a hint the opening run passed", ForwardLedByBackward.bPlanned);
			AITEST_TRUE("the path with that hint is the straight line"
				, FMath::IsNearlyEqual(ForwardLedByBackward.Chain.GetLength(), 56., LatticeTestEqualityTolerance));
			AITEST_EQUAL("a hint the opening run passed costs no solve", ForwardLedByBackward.Stats.NumSolves, Forward.Stats.NumSolves);

			// Checks that a backward front that emptied at the first station leads the whole search, since no station is farther: with the
			// start turned around it walks the corridor back and empties there, where the forward front empties without the hint.
			FEmptiedFront BackwardFrontEmptiedAtFirstStation;
			BackwardFrontEmptiedAtFirstStation.bBackward = true;
			BackwardFrontEmptiedAtFirstStation.FarthestClosedStation = 0;
			const FLatticeOutcome StartBlockedLedByBackward = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], UE_DOUBLE_PI)
				, FDirectedLocation2D(Route[1], 0.)
				, Params
				, BackwardFrontEmptiedAtFirstStation);
			AITEST_FALSE("no path turns around at the start with the backward front leading", StartBlockedLedByBackward.bPlanned);
			AITEST_TRUE("the leading backward front empties at the first station"
				, StartBlockedLedByBackward.EmptiedFront.IsSet() && StartBlockedLedByBackward.EmptiedFront->bBackward
				&& StartBlockedLedByBackward.EmptiedFront->FarthestClosedStation == 0);
			AITEST_TRUE("the walk back costs more than the forward front alone"
				, StartBlockedLedByBackward.Stats.NumSolves > StartBlocked.Stats.NumSolves);

			// Checks that the leading front gives the turn back once it spent as many solves as the budget has left: under a budget the
			// walk back alone exceeds, the forward front still gets the solves to empty and to name the first station.
			FNavDrivablePathPlanParams LeadBudget = Params;
			LeadBudget.MaxSolves = LatticeTestLeadBudgetInForwardRuns * StartBlocked.Stats.NumSolves;
			AITEST_TRUE("the walk back alone exceeds the budget", StartBlockedLedByBackward.Stats.NumSolves > LeadBudget.MaxSolves);
			const FLatticeOutcome StartBlockedUnderLeadBudget = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], UE_DOUBLE_PI)
				, FDirectedLocation2D(Route[1], 0.)
				, LeadBudget
				, BackwardFrontEmptiedAtFirstStation);
			AITEST_FALSE("no path turns around at the start under the budget", StartBlockedUnderLeadBudget.bPlanned);
			AITEST_TRUE("the forward front empties with budget left"
				, StartBlockedUnderLeadBudget.EmptiedFront.IsSet() && !StartBlockedUnderLeadBudget.EmptiedFront->bBackward
				&& StartBlockedUnderLeadBudget.Stats.NumSolves < LeadBudget.MaxSolves);
			AITEST_TRUE("the first station is blocked under the budget", StartBlockedUnderLeadBudget.BlockedLocation.IsSet()
				&& StartBlockedUnderLeadBudget.BlockedLocation.GetValue().Equals(StartBlocked.BlockedLocation.GetValue(), LatticeTestRoundingSlack));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeFailureNamesTheStationNextToTheBlockedEnd
		, "System.AI.NavDrivablePath.StationLattice.FailureNamesTheStationNextToTheBlockedEnd");

	struct FNavDrivablePathTest_StationLatticeBudgetEndsTheSearchWithoutABlockedLocation : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestNavMesh Mesh;
			MakeStraightCorridor(60., 4., Mesh);
			FPolygonFreeSpace FreeSpace(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Mesh, FreeSpace);
			const FVector2D Route[2] = { FVector2D(2., 2.), FVector2D(58., 2.) };
			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.MaxSolves = LatticeTestTinySolveBudget;
			const FLatticeOutcome Outcome = RunLattice(FreeSpace
				, Route
				, FDirectedLocation2D(Route[0], 0.)
				, FDirectedLocation2D(Route[1], UE_DOUBLE_PI)
				, Params);
			AITEST_FALSE("the budget ends the attempt", Outcome.bPlanned);
			AITEST_TRUE("the budget is checked before each solve, so at most the slope re-solve overshoots it"
				, Outcome.Stats.NumSolves >= Params.MaxSolves && Outcome.Stats.NumSolves <= Params.MaxSolves + 1);
			AITEST_FALSE("a spent budget names no blocked station", Outcome.BlockedLocation.IsSet());

			// Checks that the post-passes stop at the budget too: a budget the search spends to its last solve leaves none for shortcuts
			// or refinement.
			FTestNavMesh Wide;
			MakeStraightCorridor(60., 12., Wide);
			FPolygonFreeSpace WideSpace(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Wide, WideSpace);
			const FVector2D WideRoute[2] = { FVector2D(2., 6.), FVector2D(58., 6.) };
			const FDirectedLocation2D WideStart(WideRoute[0], 0.);
			const FDirectedLocation2D WideGoal(WideRoute[1], 0.);
			FNavDrivablePathPlanParams SearchBudget = MakeCellUnitParams(Maps::TurnRadiusInCells);
			const FLatticeOutcome Unbudgeted = RunLattice(WideSpace, WideRoute, WideStart, WideGoal, SearchBudget);
			AITEST_TRUE("the straight drive plans", Unbudgeted.bPlanned);
			AITEST_TRUE("the straight drive refines", Unbudgeted.Stats.NumShortcutSolves + Unbudgeted.Stats.NumRefineSolves > 0);
			SearchBudget.MaxSolves = Unbudgeted.Stats.NumSolves;
			const FLatticeOutcome Planned = RunLattice(WideSpace, WideRoute, WideStart, WideGoal, SearchBudget);
			AITEST_TRUE("the straight drive plans when the search spends the whole budget", Planned.bPlanned);
			AITEST_TRUE("the search spent the budget", Planned.Stats.NumSolves >= SearchBudget.MaxSolves);
			AITEST_EQUAL("shortcut and refinement get no solve once the search spent the budget"
				, Planned.Stats.NumShortcutSolves + Planned.Stats.NumRefineSolves, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeBudgetEndsTheSearchWithoutABlockedLocation
		, "System.AI.NavDrivablePath.StationLattice.BudgetEndsTheSearchWithoutABlockedLocation");

	struct FNavDrivablePathTest_StationLatticeCornerCheckRejectsTheHairpinBeforeAnySolve : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Two legs 3 wide around a wall 2 thick, joined at the far end: a hairpin narrower than 2 R.
			FTestNavMesh Mesh;
			const FVector2D Leg1[4] = { FVector2D(0., 0.), FVector2D(30., 0.), FVector2D(30., 3.), FVector2D(0., 3.) };
			const FVector2D Turn[4] = { FVector2D(27., 3.), FVector2D(30., 3.), FVector2D(30., 5.), FVector2D(27., 5.) };
			const FVector2D Leg2[4] = { FVector2D(0., 5.), FVector2D(30., 5.), FVector2D(30., 8.), FVector2D(0., 8.) };
			const int32 Leg1Poly = Mesh.AddPoly(Leg1);
			const int32 TurnPoly = Mesh.AddPoly(Turn);
			const int32 Leg2Poly = Mesh.AddPoly(Leg2);
			Mesh.AddPortal(Leg1Poly, TurnPoly, FVector2D(27., 3.), FVector2D(30., 3.));
			Mesh.AddPortal(TurnPoly, Leg2Poly, FVector2D(27., 5.), FVector2D(30., 5.));
			const FDirectedLocation2D Start(FVector2D(2., 1.5), 0.);
			const FDirectedLocation2D Goal(FVector2D(2., 6.5), UE_DOUBLE_PI);
			FTestCorridor Corridor;
			AITEST_TRUE("the corridor runs through the hairpin"
				, FindCorridor(Mesh, Start.Location, Goal.Location, TConstArrayView<int32>(), Corridor) && Corridor.Polys.Num() == 3);
			TArray<FVector2D> Route;
			StringPullCorridor(Mesh, Corridor, Start.Location, Goal.Location, Route);
			AITEST_EQUAL("the route bends twice", Route.Num(), 4);

			FPolygonFreeSpace FreeSpace(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Mesh, FreeSpace);
			const FLatticeOutcome Outcome = RunLattice(FreeSpace, Route, Start, Goal, MakeCellUnitParams(Maps::TurnRadiusInCells));
			AITEST_FALSE("the hairpin is rejected", Outcome.bPlanned);
			AITEST_TRUE("by the corner check", Outcome.Result == EStationLatticePlanResult::CornerRejected);
			AITEST_EQUAL("before any solve", Outcome.Stats.NumSolves, 0);
			AITEST_TRUE("the first vertex of the hairpin is blocked"
				, Outcome.BlockedLocation.IsSet() && Outcome.BlockedLocation.GetValue().Equals(Route[1], LatticeTestRoundingSlack));

			// Plans the zigzag: its right-angle bends sit in corridors 10 and 8 wide after erosion, which the check accepts.
			FTestScenario Zigzag;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeZigzag(), Maps::AgentRadiusInCells, nullptr, Zigzag));
			const FPlanOutcome Planned = PlanAlongRoute(Zigzag, MakeCellUnitParams(Maps::TurnRadiusInCells));
			AITEST_TRUE("the zigzag plans at R = 6", Planned.bPlanned);
			AITEST_EQUAL("without a corner rejection", Planned.Result.Stats.NumCornerRejections, 0);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeCornerCheckRejectsTheHairpinBeforeAnySolve
		, "System.AI.NavDrivablePath.StationLattice.CornerCheckRejectsTheHairpinBeforeAnySolve");

	struct FNavDrivablePathTest_StationLatticeCrossSectionLowerBoundsAreConsistentAndAdmissible : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			const FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Params);
			AITEST_TRUE("the free space builds"
				, MakeFreeSpaceAlongRoute(Scenario.Mesh, Scenario.Corridor.Polys, Scenario.Route, Params.GetFreeSpaceRange(), FreeSpace));

			FNavDrivablePathPlanStats Stats;
			TStationLatticePlanner<FPolygonFreeSpace> Planner(FreeSpace, Params, Stats);
			FJunctionChain Chain;
			AITEST_TRUE("the lattice plans the L corridor"
				, Planner.Plan(Scenario.Route, Scenario.Start, Scenario.Goal, Chain) == EStationLatticePlanResult::Planned);

			// Consistent: over every edge each bound changes by at most the chord, which no word is shorter than.
			const FStationLattice& Lattice = Planner.GetLattice();
			const TConstArrayView<FJunction> Junctions = Lattice.GetJunctions();
			int32 NumEdgesChecked = 0;
			for (int32 From = 0; From < Junctions.Num(); ++From)
			{
				const double FromBoundToGoal = Lattice.GetCrossSectionLowerBoundToGoal(From);
				const double FromBoundFromStart = Lattice.GetCrossSectionLowerBoundFromStart(From);
				const FStationLattice::FNeighbors Successors = Lattice.GetSuccessors(From);
				for (int32 Index = 0; Index < Successors.Num(); ++Index)
				{
					const int32 To = Successors.GetJunction(Index);
					const double Chord = FVector2D::Distance(Junctions[From].Location.Location, Junctions[To].Location.Location);
					AITEST_TRUE("the bound to the goal is consistent across the edge"
						, FromBoundToGoal <= Chord + Lattice.GetCrossSectionLowerBoundToGoal(To) + LatticeTestRoundingSlack);
					AITEST_TRUE("the bound from the start is consistent across the edge"
						, Lattice.GetCrossSectionLowerBoundFromStart(To) <= Chord + FromBoundFromStart + LatticeTestRoundingSlack);
					++NumEdgesChecked;
				}
			}

			AITEST_TRUE("the lattice has edges to check", NumEdgesChecked > 0);

			// Admissible: the chain the search found is at least as long as either end's bound, and both bounds see the corner.
			const double StartBound = Lattice.GetCrossSectionLowerBoundToGoal(FStationLattice::StartIndex);
			const double GoalBound = Lattice.GetCrossSectionLowerBoundFromStart(FStationLattice::GoalIndex);
			AITEST_TRUE("the chain is at least the start's bound to the goal", Chain.GetLength() >= StartBound - LatticeTestRoundingSlack);
			AITEST_TRUE("the chain is at least the goal's bound from the start", Chain.GetLength() >= GoalBound - LatticeTestRoundingSlack);
			AITEST_TRUE("the bound exceeds the straight-line distance around the corner"
				, StartBound > FVector2D::Distance(Scenario.Start.Location, Scenario.Goal.Location) + 1.);
			// Both chain the same station sequences, so the two ends agree on the whole route's bound.
			AITEST_TRUE("the two sweeps agree over the whole route", FMath::IsNearlyEqual(StartBound, GoalBound, LatticeTestEqualityTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeCrossSectionLowerBoundsAreConsistentAndAdmissible
		, "System.AI.NavDrivablePath.StationLattice.CrossSectionLowerBoundsAreConsistentAndAdmissible");

	struct FNavDrivablePathTest_StationLatticePredecessorsAreTheInverseOfTheSuccessors : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Mismatches between the two relations over a built lattice, a successor that does not list the junction among its
			// predecessors or the reverse, with the edge count through each relation.
			const auto CountMismatches = [](const FStationLattice& Lattice, int32& OutNumSuccessorEdges, int32& OutNumPredecessorEdges)
			{
				const auto Contains = [](const FStationLattice::FNeighbors& Neighbors, const int32 Junction)
				{
					for (int32 Index = 0; Index < Neighbors.Num(); ++Index)
					{
						if (Neighbors.GetJunction(Index) == Junction)
						{
							return true;
						}
					}

					return false;
				};

				int32 NumMismatches = 0;
				OutNumSuccessorEdges = 0;
				OutNumPredecessorEdges = 0;
				for (int32 Junction = 0; Junction < Lattice.GetJunctions().Num(); ++Junction)
				{
					const FStationLattice::FNeighbors Successors = Lattice.GetSuccessors(Junction);
					for (int32 Index = 0; Index < Successors.Num(); ++Index)
					{
						NumMismatches += Contains(Lattice.GetPredecessors(Successors.GetJunction(Index)), Junction) ? 0 : 1;
					}

					const FStationLattice::FNeighbors Predecessors = Lattice.GetPredecessors(Junction);
					for (int32 Index = 0; Index < Predecessors.Num(); ++Index)
					{
						NumMismatches += Contains(Lattice.GetSuccessors(Predecessors.GetJunction(Index)), Junction) ? 0 : 1;
					}

					OutNumSuccessorEdges += Successors.Num();
					OutNumPredecessorEdges += Predecessors.Num();
				}

				return NumMismatches;
			};

			// Runs the L corridor under four edge rules: the defaults, one station ahead, a reach past the cap, a reach below the spacing.
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			const FNavDrivablePathPlanParams Defaults = MakeCellUnitParams(Maps::TurnRadiusInCells);
			FPolygonFreeSpace FreeSpace(Defaults.GetFreeSpaceBucketSize(), LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Scenario.Mesh, FreeSpace);
			const int32 MaxStationsAhead[LatticeTestNumEdgeRuleVariants] = { Defaults.MaxStationsAhead, 1, 2, Defaults.MaxStationsAhead };
			const float EdgeReachInRadii[LatticeTestNumEdgeRuleVariants] = { Defaults.EdgeReachInRadii, Defaults.EdgeReachInRadii, 10.f, 0.1f };
			for (int32 Variant = 0; Variant < LatticeTestNumEdgeRuleVariants; ++Variant)
			{
				FNavDrivablePathPlanParams Params = Defaults;
				Params.MaxStationsAhead = MaxStationsAhead[Variant];
				Params.EdgeReachInRadii = EdgeReachInRadii[Variant];
				FNavDrivablePathPlanStats Stats;
				TStationLatticePlanner<FPolygonFreeSpace> Planner(FreeSpace, Params, Stats);
				FJunctionChain Chain;
				// The tables are built before the search, so whether the chain exists under the rule does not matter here.
				Planner.Plan(Scenario.Route, Scenario.Start, Scenario.Goal, Chain);
				const FStationLattice& Lattice = Planner.GetLattice();
				AITEST_TRUE("the lattice has stations", Lattice.GetStations().Num() > 1);
				int32 NumSuccessorEdges = 0;
				int32 NumPredecessorEdges = 0;
				AITEST_EQUAL("every edge is in both relations", CountMismatches(Lattice, NumSuccessorEdges, NumPredecessorEdges), 0);
				AITEST_EQUAL("both relations hold the same number of edges", NumPredecessorEdges, NumSuccessorEdges);
				AITEST_TRUE("the lattice has edges", NumSuccessorEdges > 0);
				AITEST_EQUAL("the start has no predecessor", Lattice.GetPredecessors(FStationLattice::StartIndex).Num(), 0);
				AITEST_EQUAL("the goal has no successor", Lattice.GetSuccessors(FStationLattice::GoalIndex).Num(), 0);
				AITEST_TRUE("the goal has predecessors", Lattice.GetPredecessors(FStationLattice::GoalIndex).Num() > 0);
			}

			// Routes too short for more than one station, or for any: the start and the goal are each other's last neighbor.
			FTestNavMesh Mesh;
			MakeStraightCorridor(20., 12., Mesh);
			FPolygonFreeSpace Straight(Maps::TurnRadiusInCells, LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Mesh, Straight);
			const double RouteEnds[2] = { 6., 13. };
			const int32 ExpectedStations[2] = { 0, 1 };
			for (int32 Case = 0; Case < 2; ++Case)
			{
				const FVector2D Route[2] = { FVector2D(2., 6.), FVector2D(RouteEnds[Case], 6.) };
				FNavDrivablePathPlanStats Stats;
				TStationLatticePlanner<FPolygonFreeSpace> Planner(Straight, Defaults, Stats);
				FJunctionChain Chain;
				AITEST_TRUE("the short straight drive plans"
					, Planner.Plan(Route, FDirectedLocation2D(Route[0], 0.), FDirectedLocation2D(Route[1], 0.), Chain)
						== EStationLatticePlanResult::Planned);
				const FStationLattice& Lattice = Planner.GetLattice();
				AITEST_EQUAL("the route gets the expected stations", Lattice.GetStations().Num(), ExpectedStations[Case]);
				int32 NumSuccessorEdges = 0;
				int32 NumPredecessorEdges = 0;
				AITEST_EQUAL("every edge is in both relations", CountMismatches(Lattice, NumSuccessorEdges, NumPredecessorEdges), 0);
				AITEST_EQUAL("both relations hold the same number of edges", NumPredecessorEdges, NumSuccessorEdges);
				const FStationLattice::FNeighbors StartSuccessors = Lattice.GetSuccessors(FStationLattice::StartIndex);
				const FStationLattice::FNeighbors GoalPredecessors = Lattice.GetPredecessors(FStationLattice::GoalIndex);
				AITEST_EQUAL("the goal is the start's last successor"
					, StartSuccessors.GetJunction(StartSuccessors.Num() - 1), FStationLattice::GoalIndex);
				AITEST_EQUAL("the start is the goal's last predecessor"
					, GoalPredecessors.GetJunction(GoalPredecessors.Num() - 1), FStationLattice::StartIndex);
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticePredecessorsAreTheInverseOfTheSuccessors
		, "System.AI.NavDrivablePath.StationLattice.PredecessorsAreTheInverseOfTheSuccessors");

	struct FNavDrivablePathTest_StationLatticeHeuristicScaleOneFindsShortestChain : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FTestScenario Scenario;
			AITEST_TRUE("a corridor exists", TryBuildScenario(Maps::MakeLCorridor(), Maps::AgentRadiusInCells, nullptr, Scenario));
			// The post-passes are off, so the chains compared are the ones the search found.
			FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
			Params.bEnableShortcutPass = false;
			Params.NumRefineIterations = 0;
			FPolygonFreeSpace FreeSpace(Params.GetFreeSpaceBucketSize(), LatticeTestContainmentToleranceInCells);
			MakeFreeSpace(Scenario.Mesh, FreeSpace);

			Params.HeuristicScale = 1.f;
			FNavDrivablePathPlanStats ShortestStats;
			TStationLatticePlanner<FPolygonFreeSpace> ShortestPlanner(FreeSpace, Params, ShortestStats);
			FJunctionChain ShortestChain;
			AITEST_TRUE("the L corridor plans at scale 1"
				, ShortestPlanner.Plan(Scenario.Route, Scenario.Start, Scenario.Goal, ShortestChain) == EStationLatticePlanResult::Planned);
			const int32 ShortestExpansions = ShortestStats.NumExpansions;
			const int32 ShortestSolves = ShortestStats.NumSolves;

			// Finds the shortest chain over the lattice by an exhaustive pass: junction indices rise with the station, so every predecessor
			// of a junction is settled before it, and the goal, index 1, is read last. The mesh is flat, so no word needs the slope re-solve.
			const FStationLattice& Lattice = ShortestPlanner.GetLattice();
			const TConstArrayView<FJunction> Junctions = Lattice.GetJunctions();
			TArray<double> ShortestCost;
			ShortestCost.Init(TNumericLimits<double>::Max(), Junctions.Num());
			ShortestCost[FStationLattice::StartIndex] = 0.;
			FArcPath Word;
			for (int32 From = 0; From < Junctions.Num(); ++From)
			{
				if (From == FStationLattice::GoalIndex || ShortestCost[From] == TNumericLimits<double>::Max())
				{
					continue;
				}

				const FStationLattice::FNeighbors Successors = Lattice.GetSuccessors(From);
				for (int32 Index = 0; Index < Successors.Num(); ++Index)
				{
					const int32 To = Successors.GetJunction(Index);
					const Dubins::FWordSet Words(Junctions[From].Location, Junctions[To].Location, Params.MinTurnRadius);
					if (Dubins::FindFirstWordInside(Words, FreeSpace, Word))
					{
						ShortestCost[To] = FMath::Min(ShortestCost[To], ShortestCost[From] + Word.GetLength());
					}
				}
			}

			AITEST_TRUE("scale 1 finds the shortest chain over the lattice"
				, FMath::IsNearlyEqual(ShortestChain.GetLength(), ShortestCost[FStationLattice::GoalIndex], LatticeTestEqualityTolerance));

			Params.HeuristicScale = 3.f;
			const FLatticeOutcome Scaled = RunLattice(FreeSpace, Scenario.Route, Scenario.Start, Scenario.Goal, Params);
			AITEST_TRUE("the L corridor plans at scale 3", Scaled.bPlanned);
			AITEST_INFO(FString::Printf(TEXT("scale 1: chain %.3f, %d expansions, %d solves; ")
				TEXT("scale 3: chain %.3f, %d expansions, %d solves, %d pops, %d word sets")
				, ShortestChain.GetLength(), ShortestExpansions, ShortestSolves, Scaled.Chain.GetLength(), Scaled.Stats.NumExpansions
				, Scaled.Stats.NumSolves, Scaled.Stats.NumOpenListPops, Scaled.Stats.NumEdgeWordSets));
			AITEST_TRUE("scale 3 returns a chain no shorter than the shortest"
				, Scaled.Chain.GetLength() >= ShortestChain.GetLength() - LatticeTestRoundingSlack);
			AITEST_TRUE("scale 3 orders the search differently"
				, Scaled.Stats.NumExpansions != ShortestExpansions || Scaled.Stats.NumSolves != ShortestSolves);
			AITEST_TRUE("every closed junction but the two origins took a pop", Scaled.Stats.NumOpenListPops >= Scaled.Stats.NumExpansions - 2);
			AITEST_TRUE("every word set was built in a pop"
				, Scaled.Stats.NumEdgeWordSets > 0 && Scaled.Stats.NumEdgeWordSets <= Scaled.Stats.NumOpenListPops);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeHeuristicScaleOneFindsShortestChain
		, "System.AI.NavDrivablePath.StationLattice.HeuristicScaleOneFindsShortestChain");

	struct FNavDrivablePathTest_StationLatticeStartStationPositions : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Two stations across a 12 m wide space, 12 and 24 m ahead of a start at the origin. Both lie past the 6 m edge reach, so the start's
			// edges go to the next station only, which is always a successor.
			// With StartStationPositions over PositionsPerStation the first samples that many positions, evenly across its inset cross-section; the second as before.
			FNavDrivablePathPlanParams Params;
			Params.MinTurnRadius = 400.f;
			// The junctions each station got, and the slide parameters of the first's.
			const auto CountStationJunctions = [&Params](const int32 StartPositions, int32& OutSecond, TArray<double>& OutFirstSlides)
			{
				FNavDrivablePathPlanParams LatticeParams = Params;
				LatticeParams.StartStationPositions = StartPositions;
				FStationLattice Lattice(LatticeParams);
				Lattice.Reset(FDirectedLocation2D(FVector2D::ZeroVector, 0.), FDirectedLocation2D(FVector2D(3600., 0.), 0.), 3600.);
				Lattice.AddStation(MakeLatticeTestStationAcross(1200.));
				const int32 First = Lattice.GetJunctions().Num() - LatticeTestNumEndJunctions;
				OutFirstSlides.Reset();
				for (const FJunction& Junction : Lattice.GetJunctions().RightChop(LatticeTestNumEndJunctions))
				{
					OutFirstSlides.AddUnique(Junction.SlideParameter);
				}

				Lattice.AddStation(MakeLatticeTestStationAcross(2400.));
				OutSecond = Lattice.GetJunctions().Num() - LatticeTestNumEndJunctions - First;
				return First;
			};

			const int32 NumSampled = Params.PositionsPerStation * Params.HeadingsPerStation;
			int32 Second = 0;
			TArray<double> Slides;
			AITEST_EQUAL("off: the sampled junctions", CountStationJunctions(0, Second, Slides), NumSampled);
			AITEST_EQUAL("... on every station", Second, NumSampled);
			const int32 Finer = 2 * Params.PositionsPerStation - 1;
			AITEST_EQUAL("finer: the first station samples that many positions", CountStationJunctions(Finer, Second, Slides), Finer * Params.HeadingsPerStation);
			AITEST_EQUAL("... at as many slide parameters", Slides.Num(), Finer);
			bool bEven = true;
			for (int32 Index = 0; Index < Slides.Num(); ++Index)
			{
				bEven &= FMath::IsNearlyEqual(Slides[Index], static_cast<double>(Index) / (Finer - 1), LatticeTestRoundingSlack);
			}

			AITEST_TRUE("... evenly across the inset cross-section, its ends included", bEven);
			AITEST_EQUAL("... and the second station, which the start has no edge to, as before", Second, NumSampled);
			AITEST_EQUAL("no more than PositionsPerStation changes nothing", CountStationJunctions(Params.PositionsPerStation, Second, Slides), NumSampled);
			AITEST_EQUAL("... nor fewer", CountStationJunctions(Params.PositionsPerStation - 2, Second, Slides), NumSampled);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeStartStationPositions
		, "System.AI.NavDrivablePath.StationLattice.StartStationPositions");

	struct FNavDrivablePathTest_StationLatticeFinerStartStationKeepsItsOwnPositions : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Six positions where the station samples five would lie 0.2 apart and lose 0.25, 0.5 and 0.75, the middle one on the route included.
			// The count is rounded up to k (N - 1) + 1, or to an odd one for a lone middle position, so every one of them stays.
			struct FCase
			{
				int32 PositionsPerStation;
				int32 StartStationPositions;
				int32 ExpectedPositions;
			};

			const FCase Cases[] =
			{
				{ 5, 6, 9 },
				{ 5, 9, 9 },
				{ 5, 10, 13 },
				{ 3, 4, 5 },
				{ 3, 5, 5 },
				{ 2, 3, 3 },
				{ 1, 2, 3 },
				{ 1, 3, 3 },
			};

			// The slide parameters the first station, which the start has an edge to, samples.
			const auto GetFirstStationSlides = [](const int32 PositionsPerStation, const int32 StartStationPositions)
			{
				FNavDrivablePathPlanParams Params;
				Params.MinTurnRadius = 400.f;
				Params.PositionsPerStation = PositionsPerStation;
				Params.StartStationPositions = StartStationPositions;
				FStationLattice Lattice(Params);
				Lattice.Reset(FDirectedLocation2D(FVector2D::ZeroVector, 0.), FDirectedLocation2D(FVector2D(3600., 0.), 0.), 3600.);
				Lattice.AddStation(MakeLatticeTestStationAcross(1200.));
				TArray<double> Slides;
				for (const FJunction& Junction : Lattice.GetJunctions().RightChop(LatticeTestNumEndJunctions))
				{
					Slides.AddUnique(Junction.SlideParameter);
				}

				return Slides;
			};

			for (const FCase& Case : Cases)
			{
				const TArray<double> Own = GetFirstStationSlides(Case.PositionsPerStation, 0);
				const TArray<double> Finer = GetFirstStationSlides(Case.PositionsPerStation, Case.StartStationPositions);
				AITEST_INFO(FString::Printf(TEXT("%d positions per station, %d asked at the start's: %d sampled"), Case.PositionsPerStation
					, Case.StartStationPositions, Finer.Num()));
				AITEST_EQUAL("the station samples its own count without the setting", Own.Num(), Case.PositionsPerStation);
				for (const double OwnSlide : Own)
				{
					const bool bKept = Finer.ContainsByPredicate([OwnSlide](const double Slide)
					{
						return FMath::IsNearlyEqual(Slide, OwnSlide, LatticeTestRoundingSlack);
					});
					AITEST_TRUE(*FString::Printf(TEXT("with the setting it keeps its own position at %.3f"), OwnSlide), bKept);
				}

				AITEST_EQUAL("... at the rounded-up count", Finer.Num(), Case.ExpectedPositions);
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeFinerStartStationKeepsItsOwnPositions
		, "System.AI.NavDrivablePath.StationLattice.FinerStartStationKeepsItsOwnPositions");

	struct FNavDrivablePathTest_StationLatticeShortcutPassStaysWithinItsScaleOfTheLeastChain : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The pass keeps several junctions on the zigzag. On the sliver street the search's chain is far longer than the least one.
			const Maps::FNamedMap TestedMaps[] = { { TEXT("Zigzag"), &Maps::MakeZigzag }, { TEXT("Sliver street"), &Maps::MakeSliverStreet } };
			constexpr double Scale = TStationLatticePlanner<FPolygonFreeSpace>::ShortcutHeuristicScale;
			double MaxSearchedOverLeast = 0.;
			for (const Maps::FNamedMap& TestedMap : TestedMaps)
			{
				FTestScenario Scenario;
				AITEST_TRUE("a corridor exists", TryBuildScenario(TestedMap.Make(), Maps::AgentRadiusInCells, nullptr, Scenario));
				// Refinement is off and the search does not read bEnableShortcutPass, so the first plan's chain is the input of the pass below.
				FNavDrivablePathPlanParams Params = MakeCellUnitParams(Maps::TurnRadiusInCells);
				Params.NumRefineIterations = 0;
				Params.bEnableShortcutPass = false;
				FPolygonFreeSpace FreeSpace(Params.GetFreeSpaceBucketSize(), LatticeTestContainmentToleranceInCells);
				MakeFreeSpace(Scenario.Mesh, FreeSpace);
				const FLatticeOutcome Searched = RunLattice(FreeSpace, Scenario.Route, Scenario.Start, Scenario.Goal, Params);
				AITEST_TRUE("the lattice plans without the pass", Searched.bPlanned);
				Params.bEnableShortcutPass = true;
				const FLatticeOutcome Shortened = RunLattice(FreeSpace, Scenario.Route, Scenario.Start, Scenario.Goal, Params);
				AITEST_TRUE("the lattice plans with the pass", Shortened.bPlanned);

				const double SearchedLength = Searched.Chain.GetLength();
				const double ShortenedLength = Shortened.Chain.GetLength();
				const double LeastLength = FindLeastChainLength(Searched.Chain.Junctions, FreeSpace, Params.MinTurnRadius);
				AITEST_INFO(FString::Printf(TEXT("%ls: the search's chain is %.3f over %d junctions, the pass returns %.3f over %d after %d solves, ")
					TEXT("the least chain is %.3f")
					, TestedMap.Name, SearchedLength, Searched.Chain.Junctions.Num(), ShortenedLength, Shortened.Chain.Junctions.Num()
					, Shortened.Stats.NumShortcutSolves, LeastLength));
				AITEST_TRUE("the pass solved words", Shortened.Stats.NumShortcutSolves > 0);
				AITEST_TRUE("the pass removed junctions", Shortened.Chain.Junctions.Num() < Searched.Chain.Junctions.Num());
				AITEST_TRUE("the pass keeps junctions of the search's chain and joins them inside the mesh"
					, IsShortcutOfChain(Shortened.Chain, Searched.Chain, Scenario.Mesh));
				AITEST_TRUE("no chain over the junctions is shorter than the least one", ShortenedLength >= LeastLength - LatticeTestShortcutSlack);
				AITEST_TRUE("the pass returns a chain within its scale of the least one"
					, ShortenedLength <= Scale * LeastLength + LatticeTestShortcutSlack);
				AITEST_TRUE("the pass returns a chain no longer than its input", ShortenedLength <= SearchedLength + LatticeTestShortcutSlack);
				MaxSearchedOverLeast = FMath::Max(MaxSearchedOverLeast, SearchedLength / LeastLength);

				// Checks the pass past the budget: it stops solving and still returns a chain over the words it has.
				Params.MaxSolves = Searched.Stats.NumSolves + LatticeTestShortcutSolveBudget;
				const FLatticeOutcome Budgeted = RunLattice(FreeSpace, Scenario.Route, Scenario.Start, Scenario.Goal, Params);
				AITEST_TRUE("the lattice plans when the budget ends the pass early", Budgeted.bPlanned);
				AITEST_EQUAL("the pass spends the solves the search left", Budgeted.Stats.NumShortcutSolves, LatticeTestShortcutSolveBudget);
				AITEST_TRUE("the budgeted pass keeps junctions of the search's chain and joins them inside the mesh"
					, IsShortcutOfChain(Budgeted.Chain, Searched.Chain, Scenario.Mesh));
				AITEST_TRUE("the budgeted pass returns a chain no longer than its input"
					, Budgeted.Chain.GetLength() <= SearchedLength + LatticeTestShortcutSlack);
			}

			AITEST_TRUE("on one map the search's chain is longer than the pass may return", MaxSearchedOverLeast > Scale);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeShortcutPassStaysWithinItsScaleOfTheLeastChain
		, "System.AI.NavDrivablePath.StationLattice.ShortcutPassStaysWithinItsScaleOfTheLeastChain");

	struct FNavDrivablePathTest_StationLatticeWordTurnLimitsFailAChainThatStillLoopsAfterItsPasses : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The search solves its words unbounded; the shortcut and refinement passes keep to the limits, and a chain left past them fails.
			FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			Params.bSparseFirstAttempt = false;
			FHandBuiltCase Bend(Params);
			MakeHandBuiltBend(Bend);

			FNavDrivablePathPlanStats OpenStats;
			TStationLatticePlanner<FPolygonFreeSpace> Open(Bend.FreeSpace, Params, OpenStats);
			FJunctionChain OpenChain;
			AITEST_TRUE("unbounded, the bend plans", Open.Plan(Bend.Route, Bend.Start, Bend.Goal, OpenChain) == EStationLatticePlanResult::Planned);
			AITEST_EQUAL("... with no chain that still loops", OpenStats.NumWordLoopChains, 0);
			AITEST_TRUE("... and no loop word named", !Open.GetLoopWordStart().IsSet() && Open.GetLoopWordTurn() == 0.);

			FNavDrivablePathPlanParams Bounded = Params;
			Bounded.MaxWordNetTurnInDegrees = LatticeTestMaxWordNetTurnInDegrees;
			Bounded.MaxWordArcTurnInDegrees = LatticeTestMaxWordArcTurnInDegrees;
			FNavDrivablePathPlanStats BoundedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Within(Bend.FreeSpace, Bounded, BoundedStats);
			FJunctionChain BoundedChain;
			AITEST_TRUE("within limits a car keeps to, the bend plans", Within.Plan(Bend.Route, Bend.Start, Bend.Goal, BoundedChain) == EStationLatticePlanResult::Planned);
			AITEST_TRUE("... a chain of words between its junctions", !BoundedChain.Words.IsEmpty() && BoundedChain.Junctions.Num() == BoundedChain.Words.Num() + 1);
			AITEST_TRUE("... every word within them", AreLatticeTestWordsWithinTurnLimits(BoundedChain, Bounded.GetWordTurnLimits()));
			AITEST_EQUAL("... and no chain that still loops", BoundedStats.NumWordLoopChains, 0);

			FNavDrivablePathPlanParams Tight = Params;
			Tight.MaxWordNetTurnInDegrees = LatticeTestTightWordTurnInDegrees;
			Tight.MaxWordArcTurnInDegrees = LatticeTestTightWordTurnInDegrees;
			FNavDrivablePathPlanStats TightStats;
			TStationLatticePlanner<FPolygonFreeSpace> Past(Bend.FreeSpace, Tight, TightStats);
			FJunctionChain TightChain;
			AITEST_TRUE("words of at most 10 degrees cannot turn the bend: NoChain"
				, Past.Plan(Bend.Route, Bend.Start, Bend.Goal, TightChain) == EStationLatticePlanResult::NoChain);
			AITEST_TRUE("... with solves and time left", TightStats.NumAttemptSolves() < Tight.MaxSolves && !TightStats.bPlanTimeSpent);
			AITEST_EQUAL("... the found chain counted as one that still loops", TightStats.NumWordLoopChains, 1);
			AITEST_TRUE("... and returned empty", TightChain.Junctions.IsEmpty() && TightChain.Words.IsEmpty());
			AITEST_FALSE("... naming no blocked place", Past.GetBlockedLocation().IsSet());
			AITEST_TRUE("... but how far the search from the start got", Past.GetReachedLocation().IsSet() && Past.GetReachedLocation()->Location.X > Bend.Start.Location.X);
			AITEST_TRUE("... and where the first word past the limits starts, at a sampled junction"
				, Past.GetLoopWordStart().IsSet() && IsLatticeTestJunction(Past.GetLattice(), Past.GetLoopWordStart().GetValue()));
			AITEST_TRUE("... that word turning past them", FMath::Abs(Past.GetLoopWordTurn()) > FMath::DegreesToRadians(static_cast<double>(LatticeTestTightWordTurnInDegrees)));

			// The planner passes them on, its one attempt being this lattice's.
			FPlanResult Result;
			AITEST_FALSE("the planner fails the bend too", FPlanner().Plan(Bend.FreeSpace, Bend.Route, ToDirectedLocation(Bend.Start), ToDirectedLocation(Bend.Goal), Tight, Result));
			AITEST_TRUE("... with ReachedLocation and no BlockedLocation", Result.ReachedLocation.IsSet() && !Result.BlockedLocation.IsSet());
			AITEST_TRUE("... the chain counted", Result.Stats.NumWordLoopChains >= 1);
			AITEST_TRUE("... and the loop word named, as the lattice's", Result.LoopWordStart.IsSet()
				&& Result.LoopWordStart->Equals(Past.GetLoopWordStart().GetValue(), LatticeTestEqualityTolerance, LatticeTestEqualityTolerance)
				&& FMath::IsNearlyEqual(Result.LoopWordTurn, Past.GetLoopWordTurn(), LatticeTestEqualityTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeWordTurnLimitsFailAChainThatStillLoopsAfterItsPasses
		, "System.AI.NavDrivablePath.StationLattice.WordTurnLimitsFailAChainThatStillLoopsAfterItsPasses");

	struct FNavDrivablePathTest_StationLatticeDirectChainPastTheTurnLimitsFailsThoughALongerWordFits : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A goal 16 m behind the start, facing across, in open space. Its shortest word turns 270 degrees the long way round; a longer one turns
			// the 90 the goal needs the other way. The stations lie farther apart than the route is long, so the chain is the start-to-goal word
			// alone, which neither pass can replace. The longer word fits, but it swings and turns more in total than the loop, so the chain fails.
			FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			Params.bSparseFirstAttempt = false;
			Params.StationSpacingInRadii = 10.f;
			FHandBuiltCase Behind(Params);
			AddRectangle(Behind.FreeSpace, -3000., -2000., 1500., 2000.);
			Behind.Start = FDirectedLocation2D(FVector2D(0., 0.), 0.);
			Behind.Goal = FDirectedLocation2D(FVector2D(-1600., 0.), -UE_DOUBLE_HALF_PI);
			Behind.Route = { Behind.Start.Location, Behind.Goal.Location };

			FNavDrivablePathPlanParams Bounded = Params;
			Bounded.MaxWordNetTurnInDegrees = LatticeTestMaxWordNetTurnInDegrees;
			Bounded.MaxWordArcTurnInDegrees = LatticeTestMaxWordArcTurnInDegrees;
			const FWordTurnLimits Limits = Bounded.GetWordTurnLimits();
			const Dubins::FWordSet Words(Behind.Start, Behind.Goal, Params.MinTurnRadius);
			int32 FirstWithin = INDEX_NONE;
			for (int32 Index = 0; Index < Words.NumWords() && FirstWithin == INDEX_NONE; ++Index)
			{
				FirstWithin = Words.IsWithinTurnLimits(Index, Limits) ? Index : INDEX_NONE;
			}

			AITEST_FALSE("the shortest word turns past the limits", Words.NumWords() == 0 || Words.IsWithinTurnLimits(0, Limits));
			AITEST_TRUE("... and a longer one keeps to them", FirstWithin > 0);
			const auto GetTotalTurn = [](const FArcPath& Path)
			{
				double TotalTurn = 0.;
				for (const FArcPath::FPrimitive& Primitive : Path.Primitives)
				{
					TotalTurn += Primitive.Type == EArcPathPrimitive::Straight || Primitive.Radius <= 0. ? 0. : Primitive.Length / Primitive.Radius;
				}

				return TotalTurn;
			};

			FArcPath Loop;
			Words.BuildPath(0, Loop);
			FArcPath Swing;
			AITEST_TRUE("... and fits", Dubins::FindFirstWordInside(Words, Behind.FreeSpace, Swing, Limits)
				&& FMath::IsNearlyEqual(Swing.GetLength(), Words.GetLength(FirstWithin), LatticeTestEqualityTolerance));
			AITEST_TRUE(*FString::Printf(TEXT("... yet turns more in total than the loop (%.0f against %.0f degrees)"), FMath::RadiansToDegrees(GetTotalTurn(Swing))
				, FMath::RadiansToDegrees(GetTotalTurn(Loop))), GetTotalTurn(Swing) > GetTotalTurn(Loop));

			FNavDrivablePathPlanStats OpenStats;
			TStationLatticePlanner<FPolygonFreeSpace> Open(Behind.FreeSpace, Params, OpenStats);
			FJunctionChain OpenChain;
			AITEST_TRUE("unbounded, the lattice plans", Open.Plan(Behind.Route, Behind.Start, Behind.Goal, OpenChain) == EStationLatticePlanResult::Planned);
			AITEST_TRUE("... on no station: one word from the start to the goal", Open.GetLattice().GetStations().IsEmpty() && OpenChain.Words.Num() == 1);
			AITEST_TRUE("... the shortest", FMath::IsNearlyEqual(OpenChain.Words[0].GetLength(), Words.GetLength(0), LatticeTestEqualityTolerance));

			FNavDrivablePathPlanStats BoundedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Within(Behind.FreeSpace, Bounded, BoundedStats);
			FJunctionChain BoundedChain;
			AITEST_TRUE("within the limits the chain fails", Within.Plan(Behind.Route, Behind.Start, Behind.Goal, BoundedChain) == EStationLatticePlanResult::NoChain);
			AITEST_EQUAL("... as one that still loops", BoundedStats.NumWordLoopChains, 1);
			AITEST_TRUE("... its loop word the start's", Within.GetLoopWordStart().IsSet()
				&& Within.GetLoopWordStart()->Equals(Behind.Start, LatticeTestRoundingSlack, LatticeTestRoundingSlack));
			AITEST_TRUE("... with no chain", BoundedChain.Words.IsEmpty());
			AITEST_EQUAL("... after the solves of the unbounded attempt alone", BoundedStats.NumAttemptSolves(), OpenStats.NumAttemptSolves());

			// The loop's side walled off 6 m from the route, where the longer word still fits: unbounded, the search itself takes that word.
			FHandBuiltCase Walled(Params);
			AddRectangle(Walled.FreeSpace, -3000., -2000., 1500., 600.);
			Walled.Start = Behind.Start;
			Walled.Goal = Behind.Goal;
			Walled.Route = Behind.Route;
			FNavDrivablePathPlanStats WalledStats;
			TStationLatticePlanner<FPolygonFreeSpace> WalledOpen(Walled.FreeSpace, Params, WalledStats);
			FJunctionChain WalledChain;
			AITEST_TRUE("walled off, the unbounded lattice plans the longer word"
				, WalledOpen.Plan(Walled.Route, Walled.Start, Walled.Goal, WalledChain) == EStationLatticePlanResult::Planned
				&& WalledChain.Words.Num() == 1
				&& FMath::IsNearlyEqual(WalledChain.Words[0].GetLength(), Words.GetLength(FirstWithin), LatticeTestEqualityTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeDirectChainPastTheTurnLimitsFailsThoughALongerWordFits
		, "System.AI.NavDrivablePath.StationLattice.DirectChainPastTheTurnLimitsFailsThoughALongerWordFits");

	struct FNavDrivablePathTest_StationLatticePausedSearchEndsWithTheChainOfAnUnpausedOne : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Bend(Params);
			MakeHandBuiltBend(Bend);
			FNavDrivablePathPlanStats WholeStats;
			TStationLatticePlanner<FPolygonFreeSpace> Whole(Bend.FreeSpace, Params, WholeStats);
			FJunctionChain WholeChain;
			AITEST_TRUE("unpaused, the bend plans", Whole.Plan(Bend.Route, Bend.Start, Bend.Goal, WholeChain) == EStationLatticePlanResult::Planned);
			AITEST_FALSE("... and keeps no search", Whole.IsPaused());

			// Paused after every solve: each call goes on where the last stopped.
			FNavDrivablePathPlanStats PausedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Paused(Bend.FreeSpace, Params, PausedStats);
			Paused.SetPause(1, 0.);
			FJunctionChain PausedChain;
			const EStationLatticePlanResult FirstResult = Paused.Plan(Bend.Route, Bend.Start, Bend.Goal, PausedChain);
			AITEST_TRUE("paused after a solve, Plan returns Paused", FirstResult == EStationLatticePlanResult::Paused && Paused.IsPaused());
			// Every call that pauses solved once: it looks before each pop, and one pop's solve may count its slope-corrected second solve.
			int32 FewestPausedCallSolves = PausedStats.NumSolves;
			int32 MostPausedCallSolves = PausedStats.NumSolves;
			int32 Pauses = 0;
			EStationLatticePlanResult PausedResult = FirstResult;
			while (PausedResult == EStationLatticePlanResult::Paused && Pauses < LatticeTestMaxResumes)
			{
				++Pauses;
				const int32 SolvesBefore = PausedStats.NumSolves;
				PausedResult = Paused.Resume(PausedChain);
				if (PausedResult == EStationLatticePlanResult::Paused)
				{
					FewestPausedCallSolves = FMath::Min(FewestPausedCallSolves, PausedStats.NumSolves - SolvesBefore);
					MostPausedCallSolves = FMath::Max(MostPausedCallSolves, PausedStats.NumSolves - SolvesBefore);
				}
			}

			AITEST_INFO(FString::Printf(TEXT("%d pauses over %d search solves, %d to %d per paused call"), Pauses, WholeStats.NumSolves
				, FewestPausedCallSolves, MostPausedCallSolves));
			AITEST_TRUE("each paused call kept to its one solve", FewestPausedCallSolves >= 1 && MostPausedCallSolves <= LatticeTestSolveOvershoot);
			AITEST_TRUE("the resumed search plans", PausedResult == EStationLatticePlanResult::Planned && Pauses >= 2);
			AITEST_FALSE("... keeping no search", Paused.IsPaused());
			AITEST_TRUE("... the unpaused chain", AreLatticeTestChainsEqual(PausedChain, WholeChain));
			AITEST_EQUAL("... after the same search solves", PausedStats.NumSolves, WholeStats.NumSolves);
			FJunctionChain None;
			AITEST_TRUE("Resume with no search paused: NoChain", Paused.Resume(None) == EStationLatticePlanResult::NoChain);

			// Paused at a clock time long past: a call still advances some pops before it looks at the clock.
			FNavDrivablePathPlanStats TimedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Timed(Bend.FreeSpace, Params, TimedStats);
			Timed.SetPause(0, LatticeTestPastSeconds);
			FJunctionChain TimedChain;
			int32 TimedPauses = 0;
			const EStationLatticePlanResult TimedResult = ResumeLatticeTestSearch(Timed, Timed.Plan(Bend.Route, Bend.Start, Bend.Goal, TimedChain), TimedChain, TimedPauses);
			AITEST_TRUE("paused by a clock time long past, it pauses and plans the unpaused chain"
				, TimedPauses >= 1 && TimedResult == EStationLatticePlanResult::Planned && AreLatticeTestChainsEqual(TimedChain, WholeChain));

			// A blocked U-turn: paused, the search ends as it does unpaused, with the same solves and the same blocked place.
			FHandBuiltCase Street(Params);
			MakeHandBuiltNarrowUTurn(Street);
			FNavDrivablePathPlanStats UTurnStats;
			TStationLatticePlanner<FPolygonFreeSpace> UTurn(Street.FreeSpace, Params, UTurnStats);
			FJunctionChain UTurnChain;
			AITEST_TRUE("unpaused, the narrow U-turn finds no chain", UTurn.Plan(Street.Route, Street.Start, Street.Goal, UTurnChain) == EStationLatticePlanResult::NoChain);
			FNavDrivablePathPlanStats PausedUTurnStats;
			TStationLatticePlanner<FPolygonFreeSpace> PausedUTurn(Street.FreeSpace, Params, PausedUTurnStats);
			PausedUTurn.SetPause(LatticeTestPlanTimeMinSolves, 0.);
			int32 UTurnPauses = 0;
			const EStationLatticePlanResult PausedUTurnResult = ResumeLatticeTestSearch(PausedUTurn
				, PausedUTurn.Plan(Street.Route, Street.Start, Street.Goal, UTurnChain), UTurnChain, UTurnPauses);
			AITEST_TRUE("paused, it ends the same", UTurnPauses >= 2 && PausedUTurnResult == EStationLatticePlanResult::NoChain);
			AITEST_EQUAL("... after the same solves", PausedUTurnStats.NumSolves, UTurnStats.NumSolves);
			AITEST_TRUE("... naming the same blocked place", PausedUTurn.GetBlockedLocation().IsSet() == UTurn.GetBlockedLocation().IsSet()
				&& (!UTurn.GetBlockedLocation().IsSet() || PausedUTurn.GetBlockedLocation()->Equals(UTurn.GetBlockedLocation().GetValue(), LatticeTestRoundingSlack)));

			// A paused search ended early fails as one out of solves: no chain and no block, but how far it got.
			FNavDrivablePathPlanStats EndedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Ended(Bend.FreeSpace, Params, EndedStats);
			Ended.SetPause(FMath::Max(WholeStats.NumSolves / 2, 1), 0.);
			FJunctionChain EndedChain;
			AITEST_TRUE("paused half way through the bend's search", Ended.Plan(Bend.Route, Bend.Start, Bend.Goal, EndedChain) == EStationLatticePlanResult::Paused);
			Ended.EndPausedSearch();
			AITEST_FALSE("ended, it keeps no search", Ended.IsPaused());
			AITEST_FALSE("... names no blocked place", Ended.GetBlockedLocation().IsSet());
			AITEST_TRUE("... but how far the search from the start got", Ended.GetReachedLocation().IsSet() && Ended.GetReachedLocation()->Location.X > Bend.Start.Location.X);
			AITEST_TRUE("... and Resume has nothing to go on with", Ended.Resume(EndedChain) == EStationLatticePlanResult::NoChain);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticePausedSearchEndsWithTheChainOfAnUnpausedOne
		, "System.AI.NavDrivablePath.StationLattice.PausedSearchEndsWithTheChainOfAnUnpausedOne");

	struct FNavDrivablePathTest_StationLatticeSearchOutOfSolvesNamesHowFarItGot : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Params = MakeHandBuiltParams();
			FHandBuiltCase Bend(Params);
			MakeHandBuiltBend(Bend);
			FNavDrivablePathPlanStats WholeStats;
			TStationLatticePlanner<FPolygonFreeSpace> Whole(Bend.FreeSpace, Params, WholeStats);
			FJunctionChain Chain;
			AITEST_TRUE("with its budget the bend plans", Whole.Plan(Bend.Route, Bend.Start, Bend.Goal, Chain) == EStationLatticePlanResult::Planned);
			AITEST_FALSE("... and a plan names no reached place", Whole.GetReachedLocation().IsSet());

			// Half the solves its search spent: out of solves, nothing names a block, so the farthest junction the search from the start closed stands in.
			FNavDrivablePathPlanParams Starved = Params;
			Starved.MaxSolves = FMath::Max(WholeStats.NumSolves / 2, LatticeTestTinySolveBudget);
			FNavDrivablePathPlanStats StarvedStats;
			TStationLatticePlanner<FPolygonFreeSpace> Short(Bend.FreeSpace, Starved, StarvedStats);
			AITEST_TRUE("with half its solves the bend finds no chain", Short.Plan(Bend.Route, Bend.Start, Bend.Goal, Chain) == EStationLatticePlanResult::NoChain);
			AITEST_FALSE("... names no blocked place", Short.GetBlockedLocation().IsSet());
			AITEST_TRUE("... but how far the search from the start got", Short.GetReachedLocation().IsSet());
			AITEST_TRUE("... past the start, at a sampled junction", Short.GetReachedLocation()->Location.X > Bend.Start.Location.X
				&& IsLatticeTestJunction(Short.GetLattice(), Short.GetReachedLocation().GetValue()));
			AITEST_FALSE("... and no loop word", Short.GetLoopWordStart().IsSet());

			// A failed search names the block it proved or, short of one, how far it got; never both.
			FHandBuiltCase Street(Params);
			MakeHandBuiltNarrowUTurn(Street);
			FNavDrivablePathPlanStats UTurnStats;
			TStationLatticePlanner<FPolygonFreeSpace> UTurn(Street.FreeSpace, Params, UTurnStats);
			AITEST_TRUE("the narrow U-turn finds no chain", UTurn.Plan(Street.Route, Street.Start, Street.Goal, Chain) == EStationLatticePlanResult::NoChain);
			AITEST_INFO(FString::Printf(TEXT("the narrow U-turn: %d solves, blocked place %d, reached place %d"), UTurnStats.NumSolves
				, UTurn.GetBlockedLocation().IsSet() ? 1 : 0, UTurn.GetReachedLocation().IsSet() ? 1 : 0));
			AITEST_TRUE("... it names one of the two places", UTurn.GetBlockedLocation().IsSet() != UTurn.GetReachedLocation().IsSet());

			// The planner passes the reached place on, its one attempt being this lattice's.
			FNavDrivablePathPlanParams StarvedDense = Starved;
			StarvedDense.bSparseFirstAttempt = false;
			FPlanResult Result;
			AITEST_FALSE("the planner fails the starved bend", FPlanner().Plan(Bend.FreeSpace, Bend.Route, ToDirectedLocation(Bend.Start), ToDirectedLocation(Bend.Goal), StarvedDense, Result));
			AITEST_TRUE("... with ReachedLocation and no BlockedLocation", Result.ReachedLocation.IsSet() && !Result.BlockedLocation.IsSet());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticeSearchOutOfSolvesNamesHowFarItGot
		, "System.AI.NavDrivablePath.StationLattice.SearchOutOfSolvesNamesHowFarItGot");

	struct FNavDrivablePathTest_StationLatticePlanDeadlineEndsTheSearchOnceItsFloorOfSolvesIsSpent : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// The stats' clock: no deadline is never spent; a deadline long past is, and stays spent.
			FNavDrivablePathPlanStats Clock;
			AITEST_FALSE("no deadline: never spent", Clock.IsPastPlanDeadline() || Clock.bPlanTimeSpent);
			Clock.PlanDeadlineSeconds = LatticeTestPastSeconds;
			AITEST_TRUE("a deadline long past: spent", Clock.IsPastPlanDeadline() && Clock.bPlanTimeSpent);
			Clock.PlanDeadlineSeconds = 0.;
			AITEST_TRUE("... and latched", Clock.IsPastPlanDeadline());

			// The params look at the clock only once the call spent its floor of solves.
			FNavDrivablePathPlanParams Floored = MakeHandBuiltParams();
			Floored.PlanTimeMinSolves = LatticeTestPlanTimeMinSolves;
			FNavDrivablePathPlanStats Early;
			Early.PlanDeadlineSeconds = LatticeTestPastSeconds;
			AITEST_FALSE("under the floor, a deadline long past is not looked at", Floored.IsPlanTimeSpent(Early, LatticeTestPlanTimeMinSolves - 1) || Early.bPlanTimeSpent);
			AITEST_TRUE("at the floor it is, and spent", Floored.IsPlanTimeSpent(Early, LatticeTestPlanTimeMinSolves) && Early.bPlanTimeSpent);

			// A blocked U-turn's search, free, then with a deadline long past: it stops at its first look at the clock past the floor, naming no place.
			FHandBuiltCase Street(Floored);
			MakeHandBuiltNarrowUTurn(Street);
			const FLatticeOutcome Free = RunLattice(Street.FreeSpace, Street.Route, Street.Start, Street.Goal, Floored);
			AITEST_TRUE("free, the narrow U-turn searches past the floor and finds no chain"
				, !Free.bPlanned && !Free.Stats.bPlanTimeSpent && Free.Stats.NumSolves > LatticeTestPlanTimeMinSolves + LatticeTestSolveOvershoot);
			FNavDrivablePathPlanStats LateStats;
			LateStats.PlanDeadlineSeconds = LatticeTestPastSeconds;
			TStationLatticePlanner<FPolygonFreeSpace> Late(Street.FreeSpace, Floored, LateStats);
			FJunctionChain Chain;
			AITEST_TRUE("past its deadline: NoChain", Late.Plan(Street.Route, Street.Start, Street.Goal, Chain) == EStationLatticePlanResult::NoChain);
			AITEST_TRUE("... its time spent", LateStats.bPlanTimeSpent);
			AITEST_INFO(FString::Printf(TEXT("%d solves past the deadline, %d free"), LateStats.NumSolves, Free.Stats.NumSolves));
			AITEST_TRUE("... after its floor of solves and no more than a solve past it"
				, LateStats.NumSolves >= LatticeTestPlanTimeMinSolves && LateStats.NumSolves <= LatticeTestPlanTimeMinSolves + LatticeTestSolveOvershoot);
			AITEST_FALSE("... naming no blocked place", Late.GetBlockedLocation().IsSet());
			AITEST_FALSE("... and no emptied front, which only a search with time left proves", Late.GetEmptiedFront().IsSet());

			// A floor above what the search spends never looks at the clock: the search runs whole.
			FNavDrivablePathPlanParams HighFloor = Floored;
			HighFloor.PlanTimeMinSolves = Free.Stats.NumAttemptSolves() + 1;
			FNavDrivablePathPlanStats HighStats;
			HighStats.PlanDeadlineSeconds = LatticeTestPastSeconds;
			TStationLatticePlanner<FPolygonFreeSpace> Whole(Street.FreeSpace, HighFloor, HighStats);
			AITEST_TRUE("a floor above the search's solves: it runs whole", Whole.Plan(Street.Route, Street.Start, Street.Goal, Chain) == EStationLatticePlanResult::NoChain
				&& !HighStats.bPlanTimeSpent && HighStats.NumSolves == Free.Stats.NumSolves);
			AITEST_TRUE("... naming the free search's blocked place", Free.BlockedLocation.IsSet() && Whole.GetBlockedLocation().IsSet()
				&& Whole.GetBlockedLocation()->Equals(Free.BlockedLocation.GetValue(), LatticeTestRoundingSlack));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_StationLatticePlanDeadlineEndsTheSearchOnceItsFloorOfSolvesIsSpent
		, "System.AI.NavDrivablePath.StationLattice.PlanDeadlineEndsTheSearchOnceItsFloorOfSolvesIsSpent");
}
