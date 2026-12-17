// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathDubins.h"
#include "NavDrivablePathFreeSpace.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathTestsCommon.h"
#include "NavDrivablePathTypes.h"

namespace UE::NavDrivablePath::Test
{
	namespace
	{
		/** Random pairs each sweep solves. */
		constexpr int32 NumSweepPairs = 2000;

		/** Words a sweep must have checked, so a word set that came out empty would fail it. */
		constexpr int32 MinWordsChecked = 4000;

		/** The sweeps draw their states from the square this far from the origin on each axis. */
		constexpr double DubinsSampleHalfExtent = 20.;

		/** The sweeps draw their radius from DubinsMinSampleRadius over a span of DubinsSampleRadiusSpan. */
		constexpr double DubinsMinSampleRadius = 1.;
		constexpr double DubinsSampleRadiusSpan = 4.;

		/** Slack where only the rounding of a sum intervenes: lengths and the start state a path copies. */
		constexpr double DubinsFineTolerance = 1e-9;

		/** Slack of a state reached through several primitives, and of a length compared across words. */
		constexpr double DubinsCoarseTolerance = 1e-6;

		/** Containment tolerance of the boxes the fallback test builds. */
		constexpr double DubinsBoxContainmentTolerance = 1e-9;

		/** Chord tolerance of the tessellation test. */
		constexpr double DubinsChordTolerance = 0.01;

		/** Share of the arc length the polyline at DubinsChordTolerance keeps at least. */
		constexpr double DubinsMinChordLengthFraction = 0.99;

		/** Random pairs the turn-limit sweep solves, each searched in the open box too. */
		constexpr int32 DubinsNumTurnLimitPairs = 500;

		/** Words the turn-limit sweep must have checked. */
		constexpr int32 DubinsMinTurnLimitWords = 1000;

		/** Turn limits the turn-limit tests set, in degrees: no loop, and the arc of a U-turn narrower than the circle. */
		constexpr float DubinsTestMaxNetTurnInDegrees = 225.f;
		constexpr float DubinsTestMaxArcTurnInDegrees = 270.f;

		/** Half extent of the open box the turn-limit sweep searches in, which holds every word of the sweep's pairs. */
		constexpr double DubinsOpenBoxHalfExtent = 100.;

		/** Net turn and largest arc of Path in radians, the net positive where the heading increases, a right turn in world space. */
		void GetDubinsTestPathTurns(const FArcPath& Path, double& OutNetTurn, double& OutLargestArcTurn)
		{
			OutNetTurn = 0.;
			OutLargestArcTurn = 0.;
			for (const FArcPath::FPrimitive& Primitive : Path.Primitives)
			{
				if (Primitive.Type == EArcPathPrimitive::Straight || Primitive.Radius <= 0.)
				{
					continue;
				}

				const double ArcTurn = Primitive.Length / Primitive.Radius;
				OutNetTurn += Primitive.Type == EArcPathPrimitive::TurnRight ? ArcTurn : -ArcTurn;
				OutLargestArcTurn = FMath::Max(OutLargestArcTurn, ArcTurn);
			}
		}

		FDirectedLocation2D DrawSampleState(FDeterministicRandom& InOutRandom)
		{
			return InOutRandom.NextDirectedLocation(FVector2D(-DubinsSampleHalfExtent, -DubinsSampleHalfExtent)
				, FVector2D(DubinsSampleHalfExtent, DubinsSampleHalfExtent));
		}

		double DrawSampleRadius(FDeterministicRandom& InOutRandom)
		{
			return DubinsMinSampleRadius + InOutRandom.Next() * DubinsSampleRadiusSpan;
		}
	}

	struct FNavDrivablePathTest_DubinsEveryWordEndsAtTheRequestedState : FAITestBase
	{
		virtual bool InstantTest() override
		{
			constexpr uint32 Seed = 42;
			FDeterministicRandom Random(Seed);
			int32 NumChecked = 0;
			TArray<FArcPath, TInlineAllocator<Dubins::MaxWords>> Words;
			for (int32 Pair = 0; Pair < NumSweepPairs; ++Pair)
			{
				const FDirectedLocation2D From = DrawSampleState(Random);
				const FDirectedLocation2D To = DrawSampleState(Random);
				const double Radius = DrawSampleRadius(Random);
				SolveAllWords(From, To, Radius, Words);
				for (const FArcPath& Word : Words)
				{
					AITEST_TRUE("word ends at the requested state", Word.GetEnd().Equals(To, DubinsCoarseTolerance, DubinsCoarseTolerance));
					AITEST_TRUE("word is at least as long as the chord"
						, Word.GetLength() >= FVector2D::Distance(From.Location, To.Location) - DubinsFineTolerance);
					++NumChecked;
				}
			}

			AITEST_TRUE("enough words existed to mean anything", NumChecked > MinWordsChecked);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsEveryWordEndsAtTheRequestedState
		, "System.AI.NavDrivablePath.Dubins.EveryWordEndsAtTheRequestedState");

	/** The set's lengths are the built paths' lengths, the words come shortest first, and every built word ends at To. */
	struct FNavDrivablePathTest_DubinsWordSetLengthsMatchTheBuiltPaths : FAITestBase
	{
		virtual bool InstantTest() override
		{
			constexpr uint32 Seed = 5;
			FDeterministicRandom Random(Seed);
			int32 NumChecked = 0;
			FArcPath Path;
			for (int32 Pair = 0; Pair < NumSweepPairs; ++Pair)
			{
				const double Radius = DrawSampleRadius(Random);
				// Pairs up to a few radii apart, so the arc-middle words, which exist only when the centers lie within four radii, occur often.
				const double Reach = Radius * (Random.Next() < 0.5 ? 3. : 12.);
				const FDirectedLocation2D From = DrawSampleState(Random);
				const FVector2D Offset = Random.NextPoint(FVector2D(-1., -1.), FVector2D(1., 1.));
				const FDirectedLocation2D To(From.Location + Offset * Reach, Random.Next() * UE_DOUBLE_TWO_PI);
				const Dubins::FWordSet Words(From, To, Radius);
				AITEST_TRUE("the set keeps its pair", Words.GetFrom().Equals(From, 0., 0.) && Words.GetTo().Equals(To, 0., 0.));
				for (int32 Index = 0; Index < Words.NumWords(); ++Index)
				{
					Words.BuildPath(Index, Path);
					AITEST_TRUE("the set's length is the built path's within the planner's cost epsilon"
						, FMath::IsNearlyEqual(Words.GetLength(Index), Path.GetLength(), DubinsFineTolerance));
					AITEST_TRUE("the words come shortest first", Index == 0 || Words.GetLength(Index - 1) <= Words.GetLength(Index));
					AITEST_TRUE("the built word ends at To", Path.GetEnd().Equals(To, DubinsCoarseTolerance, DubinsCoarseTolerance));
					++NumChecked;
				}
			}

			AITEST_TRUE("enough words existed to mean anything", NumChecked > MinWordsChecked);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsWordSetLengthsMatchTheBuiltPaths
		, "System.AI.NavDrivablePath.Dubins.WordSetLengthsMatchTheBuiltPaths");

	struct FNavDrivablePathTest_DubinsStraightAheadIsAPureStraight : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FArcPath Path;
			AITEST_TRUE("a word exists"
				, TrySolveShortestPath(FDirectedLocation2D(FVector2D(0., 0.), 0.), FDirectedLocation2D(FVector2D(10., 0.), 0.), 2., Path));
			AITEST_TRUE("length equals the distance", FMath::IsNearlyEqual(Path.GetLength(), 10., DubinsFineTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsStraightAheadIsAPureStraight
		, "System.AI.NavDrivablePath.Dubins.StraightAheadIsAPureStraight");

	struct FNavDrivablePathTest_DubinsUTurnIntoALaneTwoRadiiAwayIsAHalfCircle : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const double Radius = 3.;
			FArcPath Path;
			const FDirectedLocation2D From(FVector2D(0., 0.), 0.);
			const FDirectedLocation2D To(FVector2D(0., 2. * Radius), UE_DOUBLE_PI);
			AITEST_TRUE("a word exists", TrySolveShortestPath(From, To, Radius, Path));
			AITEST_TRUE("length is half a circle", FMath::IsNearlyEqual(Path.GetLength(), UE_DOUBLE_PI * Radius, DubinsCoarseTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsUTurnIntoALaneTwoRadiiAwayIsAHalfCircle
		, "System.AI.NavDrivablePath.Dubins.UTurnIntoALaneTwoRadiiAwayIsAHalfCircle");

	struct FNavDrivablePathTest_DubinsLocationAtDistanceAndTessellationFollowThePath : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FDirectedLocation2D From(FVector2D(1., 2.), 0.3);
			const FDirectedLocation2D To(FVector2D(-5., 7.), 2.5);
			FArcPath Path;
			AITEST_TRUE("a word exists", TrySolveShortestPath(From, To, 2., Path));
			AITEST_TRUE("distance 0 is the start", Path.GetDirectedLocationAtDistance(0.).Equals(From, DubinsFineTolerance, DubinsFineTolerance));
			AITEST_TRUE("full distance is the goal"
				, Path.GetDirectedLocationAtDistance(Path.GetLength()).Equals(To, DubinsCoarseTolerance, DubinsCoarseTolerance));

			TArray<FVector2D> Points;
			TArray<int32> PrimitiveIndexPerPoint;
			Path.Tessellate(DubinsChordTolerance, Points, PrimitiveIndexPerPoint);
			AITEST_TRUE("polyline has interior points", Points.Num() > 3);
			AITEST_EQUAL("one primitive index per point", PrimitiveIndexPerPoint.Num(), Points.Num());
			AITEST_TRUE("polyline starts at the start", Points[0].Equals(From.Location, DubinsFineTolerance));
			AITEST_TRUE("polyline ends at the goal", Points.Last().Equals(To.Location, DubinsCoarseTolerance));
			double PolylineLength = 0.;
			for (int32 Index = 1; Index < Points.Num(); ++Index)
			{
				PolylineLength += FVector2D::Distance(Points[Index - 1], Points[Index]);
			}

			AITEST_TRUE("chords are shorter than arcs", PolylineLength <= Path.GetLength() + DubinsFineTolerance);
			AITEST_TRUE("chords are close to the arcs", PolylineLength >= Path.GetLength() * DubinsMinChordLengthFraction);
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsLocationAtDistanceAndTessellationFollowThePath
		, "System.AI.NavDrivablePath.Dubins.LocationAtDistanceAndTessellationFollowThePath");

	struct FNavDrivablePathTest_DubinsShortestPathInsideFallsBackToALongerWord : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// From a 60 degree heading at (5, 7.5) to a reversed heading at (55, 8.5) with radius 4, the shortest word swings up to y 16.5
			// and the next one stays between y 0.5 and 9.5, by the Dubins formulas on these inputs.
			FPolygonFreeSpace FreeSpace(60., DubinsBoxContainmentTolerance);
			AddRectangle(FreeSpace, 0., 0., 60., 10.);
			const FDirectedLocation2D From(FVector2D(5., 7.5), UE_DOUBLE_PI / 3.);
			const FDirectedLocation2D To(FVector2D(55., 8.5), UE_DOUBLE_PI);
			FArcPath Shortest;
			FArcPath Fitting;
			AITEST_TRUE("an obstacle-free word exists", TrySolveShortestPath(From, To, 4., Shortest));
			AITEST_FALSE("the shortest word swings out of the box", FreeSpace.IsArcPathInside(Shortest));
			AITEST_TRUE("a longer word fits the box", Dubins::SolveShortestPathInside(From, To, 4., FreeSpace, Fitting));
			AITEST_TRUE("the fitting word is longer than the free one", Fitting.GetLength() > Shortest.GetLength() + DubinsCoarseTolerance);
			AITEST_TRUE("the fitting word stays inside", FreeSpace.IsArcPathInside(Fitting));

			// A box too narrow for any word's swing forces none.
			FPolygonFreeSpace Narrow(60., DubinsBoxContainmentTolerance);
			AddRectangle(Narrow, 0., 7., 60., 9.);
			AITEST_FALSE("the free word leaves the narrow box", Narrow.IsArcPathInside(Shortest));
			AITEST_FALSE("no word fits a box narrower than every swing", Dubins::SolveShortestPathInside(From, To, 4., Narrow, Fitting));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsShortestPathInsideFallsBackToALongerWord
		, "System.AI.NavDrivablePath.Dubins.ShortestPathInsideFallsBackToALongerWord");

	/**
	 * A word's net turn and largest arc are its built path's, the net positive to the right as EArcPathPrimitive::TurnRight turns, and the
	 * turn limits pass exactly the words within both; the search inside a free space skips the others.
	 */
	struct FNavDrivablePathTest_DubinsTurnLimitsPassOnlyTheWordsWithinThem : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FNavDrivablePathPlanParams Off;
			const FWordTurnLimits Unbounded = Off.GetWordTurnLimits();
			AITEST_TRUE("the limits are off by default", Off.MaxWordNetTurnInDegrees == 0.f && Off.MaxWordArcTurnInDegrees == 0.f);
			AITEST_TRUE("... and then bound nothing", Unbounded.MaxNetTurn == TNumericLimits<double>::Max() && Unbounded.MaxArcTurn == TNumericLimits<double>::Max());
			FNavDrivablePathPlanParams Params;
			Params.MaxWordNetTurnInDegrees = DubinsTestMaxNetTurnInDegrees;
			Params.MaxWordArcTurnInDegrees = DubinsTestMaxArcTurnInDegrees;
			const FWordTurnLimits Limits = Params.GetWordTurnLimits();
			AITEST_TRUE("the settings come in radians"
				, FMath::IsNearlyEqual(Limits.MaxNetTurn, FMath::DegreesToRadians(static_cast<double>(DubinsTestMaxNetTurnInDegrees)), DubinsFineTolerance)
					&& FMath::IsNearlyEqual(Limits.MaxArcTurn, FMath::DegreesToRadians(static_cast<double>(DubinsTestMaxArcTurnInDegrees)), DubinsFineTolerance));
			AITEST_TRUE("... which bound the words, as the defaults do not", Limits.IsBounded() && !Unbounded.IsBounded());

			FPolygonFreeSpace Open(DubinsOpenBoxHalfExtent, DubinsBoxContainmentTolerance);
			AddRectangle(Open, -DubinsOpenBoxHalfExtent, -DubinsOpenBoxHalfExtent, DubinsOpenBoxHalfExtent, DubinsOpenBoxHalfExtent);
			constexpr uint32 Seed = 11;
			FDeterministicRandom Random(Seed);
			int32 NumChecked = 0;
			int32 NumPastTheLimits = 0;
			FArcPath Path;
			FArcPath Found;
			for (int32 Pair = 0; Pair < DubinsNumTurnLimitPairs; ++Pair)
			{
				const FDirectedLocation2D From = DrawSampleState(Random);
				const FDirectedLocation2D To = DrawSampleState(Random);
				const double Radius = DrawSampleRadius(Random);
				const Dubins::FWordSet Words(From, To, Radius);
				const double HeadingChange = Planar::WrapToPi(To.GetHeadingInRadians() - From.GetHeadingInRadians());
				AITEST_TRUE("the least turn is the heading change the pair needs, at most a half turn"
					, FMath::IsNearlyEqual(Words.GetLeastTurn(), FMath::Abs(HeadingChange), DubinsCoarseTolerance));
				int32 FirstWithin = INDEX_NONE;
				for (int32 Index = 0; Index < Words.NumWords(); ++Index)
				{
					Words.BuildPath(Index, Path);
					double NetTurn = 0.;
					double LargestArcTurn = 0.;
					GetDubinsTestPathTurns(Path, NetTurn, LargestArcTurn);
					AITEST_TRUE("the net turn is the built path's, positive to the right", FMath::IsNearlyEqual(Words.GetNetTurn(Index), NetTurn, DubinsCoarseTolerance));
					AITEST_TRUE("... the heading change the pair needs, give or take whole turns"
						, FMath::IsNearlyZero(Planar::WrapToPi(NetTurn - HeadingChange), DubinsCoarseTolerance));
					AITEST_TRUE("the largest arc is the built path's", FMath::IsNearlyEqual(Words.GetLargestArcTurn(Index), LargestArcTurn, DubinsCoarseTolerance));
					const bool bWithin = FMath::Abs(Words.GetNetTurn(Index)) <= Limits.MaxNetTurn && Words.GetLargestArcTurn(Index) <= Limits.MaxArcTurn;
					AITEST_TRUE("the limits pass a word within both, and no other", Words.IsWithinTurnLimits(Index, Limits) == bWithin);
					AITEST_TRUE("unbounded limits pass every word", Words.IsWithinTurnLimits(Index, Unbounded));
					NumPastTheLimits += bWithin ? 0 : 1;
					if (bWithin && FirstWithin == INDEX_NONE)
					{
						FirstWithin = Index;
					}

					++NumChecked;
				}

				// Every word fits the open box, so the search returns the first word within the limits, and none when all turn past them.
				const bool bFound = Dubins::FindFirstWordInside(Words, Open, Found, Limits);
				AITEST_TRUE("the bounded search finds a word when one is within the limits", bFound == (FirstWithin != INDEX_NONE));
				AITEST_TRUE("... the shortest of them", !bFound || FMath::IsNearlyEqual(Found.GetLength(), Words.GetLength(FirstWithin), DubinsFineTolerance));
			}

			AITEST_TRUE("enough words existed to mean anything", NumChecked > DubinsMinTurnLimitWords);
			AITEST_TRUE("some turned past the limits", NumPastTheLimits > 0);

			// A pair whose ends need 75 degrees one way, too close for any word to turn the short way: the shortest word turns 285 the other way.
			constexpr double JoinRadius = 358.8;
			const Dubins::FWordSet Join(FDirectedLocation2D(FVector2D(0., 0.), FMath::DegreesToRadians(-129.2))
				, FDirectedLocation2D(FVector2D(-225., 153.), FMath::DegreesToRadians(-54.1)), JoinRadius);
			AITEST_TRUE("the join pair has words", Join.NumWords() > 0);
			AITEST_TRUE("... it needs 75 degrees, a right turn", FMath::IsNearlyEqual(FMath::RadiansToDegrees(Join.GetLeastTurn()), 75.1, 0.5));
			AITEST_TRUE("... its shortest word turns 285 to the left", FMath::IsNearlyEqual(FMath::RadiansToDegrees(Join.GetNetTurn(0)), -284.9, 1.));
			int32 NumJoinWithin = 0;
			for (int32 Index = 0; Index < Join.NumWords(); ++Index)
			{
				NumJoinWithin += Join.IsWithinTurnLimits(Index, Limits) ? 1 : 0;
			}

			AITEST_EQUAL("... and no word of it is within the limits", NumJoinWithin, 0);
			FPolygonFreeSpace Wide(JoinRadius * 10., DubinsBoxContainmentTolerance);
			AddRectangle(Wide, -JoinRadius * 10., -JoinRadius * 10., JoinRadius * 10., JoinRadius * 10.);
			AITEST_TRUE("unbounded, the search takes the long way round", Dubins::FindFirstWordInside(Join, Wide, Found));
			AITEST_FALSE("bounded, it finds no word", Dubins::FindFirstWordInside(Join, Wide, Found, Limits));
			AITEST_FALSE("... nor does the shortest-path search", Dubins::SolveShortestPathInside(Join.GetFrom(), Join.GetTo(), JoinRadius, Wide, Found, Limits));

			// A U-turn narrower than the circle sweeps about 263 degrees in its middle arc, which the arc limit keeps.
			const Dubins::FWordSet Omega(FDirectedLocation2D(FVector2D(0., 0.), 0.), FDirectedLocation2D(FVector2D(0., 400.), UE_DOUBLE_PI), 400.);
			AITEST_TRUE("a narrow U-turn's shortest word is within the limits", Omega.NumWords() > 0 && Omega.IsWithinTurnLimits(0, Limits));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_DubinsTurnLimitsPassOnlyTheWordsWithinThem
		, "System.AI.NavDrivablePath.Dubins.TurnLimitsPassOnlyTheWordsWithinThem");
}
