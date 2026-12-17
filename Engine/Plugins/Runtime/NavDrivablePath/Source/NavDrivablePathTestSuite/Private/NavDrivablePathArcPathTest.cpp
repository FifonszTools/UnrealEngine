// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Logging/LogVerbosity.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathTestsCommon.h"
#include "NavDrivablePathTypes.h"

namespace UE::NavDrivablePath::Test
{
	namespace
	{
		/** Chord tolerance of the tessellation tests. */
		constexpr double ArcPathChordTolerance = 0.1;

		/** Slack of a location or heading reached by advancing along a primitive. */
		constexpr double ArcPathRoundingTolerance = 1e-9;

		/** Slack of a value copied or summed, which rounding barely touches. */
		constexpr double ArcPathExactTolerance = 1e-12;

		/** Slack of a turn measure compared in degrees. */
		constexpr double ArcPathTurnToleranceInDegrees = 1e-6;

		/** Radius of the arcs the turn-measure test builds. */
		constexpr double ArcPathTurnRadius = 4.;

		/** Length of the straights the turn-measure test builds. */
		constexpr double ArcPathTurnStraightLength = 3.;

		/** Builds arcs of ArcPathTurnRadius from a start heading facing +X: a positive turn in degrees turns right, a negative one left, 0 is a straight. */
		FArcPath MakeArcPathTestTurns(const double StartHeadingInDegrees, const TConstArrayView<double> TurnsInDegrees)
		{
			FArcPath Path;
			Path.Start = FDirectedLocation2D(FVector2D(0., 0.), FMath::DegreesToRadians(StartHeadingInDegrees));
			for (const double TurnInDegrees : TurnsInDegrees)
			{
				FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
				if (TurnInDegrees == 0.)
				{
					Primitive.Length = ArcPathTurnStraightLength;
					continue;
				}

				Primitive.Type = TurnInDegrees > 0. ? EArcPathPrimitive::TurnRight : EArcPathPrimitive::TurnLeft;
				Primitive.Radius = ArcPathTurnRadius;
				Primitive.Length = ArcPathTurnRadius * FMath::DegreesToRadians(FMath::Abs(TurnInDegrees));
			}

			return Path;
		}

		/** Side of the block the route-relative test drives round, in ArcPathTurnRadius: long enough that a circle on a side stays nearest it. */
		constexpr double ArcPathBlockSideInRadii = 10.;

		/** Largest heading change a quarter-turn corner adds against its route: the path turns half of it before passing the corner's bisector. */
		constexpr double ArcPathCornerTransientInDegrees = 45.;

		/** The same for a U-turn where the route reverses: half of its half turn. */
		constexpr double ArcPathUTurnTransientInDegrees = 90.;

		/**
		 * Drives round a block from facing +X: four times a straight of ArcPathBlockSideInRadii radii, then a right quarter turn of
		 * ArcPathTurnRadius, and a last straight, so the path ends facing +X as it starts. ExtraTurnsInDegrees, read as MakeArcPathTestTurns
		 * reads them, are driven in the middle of the second side. OutRoute receives the route the path follows: the start, each corner's tip,
		 * where the straights into and out of the quarter turn meet, and the end.
		 */
		FArcPath MakeArcPathRoundABlock(const TConstArrayView<double> ExtraTurnsInDegrees, TArray<FVector2D>& OutRoute)
		{
			constexpr double Side = ArcPathBlockSideInRadii * ArcPathTurnRadius;
			FArcPath Path;
			Path.Start = FDirectedLocation2D(FVector2D(0., 0.), 0.);
			FDirectedLocation2D State = Path.Start;
			const auto AddPrimitive = [&Path, &State](const EArcPathPrimitive Type, const double Length, const double Radius)
			{
				FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
				Primitive.Type = Type;
				Primitive.Length = Length;
				Primitive.Radius = Radius;
				State = FArcPath::Advance(State, Primitive);
			};

			OutRoute = { Path.Start.Location };
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				if (Corner == 1)
				{
					AddPrimitive(EArcPathPrimitive::Straight, 0.5 * Side, 0.);
					for (const FArcPath::FPrimitive& Extra : MakeArcPathTestTurns(0., ExtraTurnsInDegrees).Primitives)
					{
						AddPrimitive(Extra.Type, Extra.Length, Extra.Radius);
					}

					AddPrimitive(EArcPathPrimitive::Straight, 0.5 * Side, 0.);
				}
				else
				{
					AddPrimitive(EArcPathPrimitive::Straight, Side, 0.);
				}

				// A quarter turn's tip lies one radius ahead of where the turn starts.
				OutRoute.Add(State.Location + ArcPathTurnRadius * State.GetDirection());
				AddPrimitive(EArcPathPrimitive::TurnRight, ArcPathTurnRadius * UE_DOUBLE_HALF_PI, ArcPathTurnRadius);
			}

			AddPrimitive(EArcPathPrimitive::Straight, Side, 0.);
			OutRoute.Add(State.Location);
			return Path;
		}

		/**
		 * Drives one right corner from facing +X: a straight of ArcPathBlockSideInRadii radii, the first half of a right quarter turn of
		 * ArcPathTurnRadius, ExtraTurnsInDegrees read as MakeArcPathTestTurns reads them, the second half, and another straight. Extra turns
		 * that end where they start leave the corner's tip one radius ahead of where the quarter turn starts. OutRoute receives the start,
		 * that tip and the end.
		 */
		FArcPath MakeArcPathCorner(const TConstArrayView<double> ExtraTurnsInDegrees, TArray<FVector2D>& OutRoute)
		{
			constexpr double Side = ArcPathBlockSideInRadii * ArcPathTurnRadius;
			FArcPath Path;
			Path.Start = FDirectedLocation2D(FVector2D(0., 0.), 0.);
			const auto AddPrimitive = [&Path](const EArcPathPrimitive Type, const double Length, const double Radius)
			{
				FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
				Primitive.Type = Type;
				Primitive.Length = Length;
				Primitive.Radius = Radius;
			};

			AddPrimitive(EArcPathPrimitive::Straight, Side, 0.);
			const FDirectedLocation2D CornerStart = FArcPath::Advance(Path.Start, Path.Primitives[0]);
			AddPrimitive(EArcPathPrimitive::TurnRight, 0.5 * ArcPathTurnRadius * UE_DOUBLE_HALF_PI, ArcPathTurnRadius);
			for (const FArcPath::FPrimitive& Extra : MakeArcPathTestTurns(0., ExtraTurnsInDegrees).Primitives)
			{
				AddPrimitive(Extra.Type, Extra.Length, Extra.Radius);
			}

			AddPrimitive(EArcPathPrimitive::TurnRight, 0.5 * ArcPathTurnRadius * UE_DOUBLE_HALF_PI, ArcPathTurnRadius);
			AddPrimitive(EArcPathPrimitive::Straight, Side, 0.);
			OutRoute = { Path.Start.Location, CornerStart.Location + ArcPathTurnRadius * CornerStart.GetDirection(), Path.GetEnd().Location };
			return Path;
		}
	}

	struct FNavDrivablePathTest_ArcPathTessellateKeepsChordErrorUnderTolerance : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const double Radius = 10.;
			const FDirectedLocation2D Start(FVector2D(0., 0.), 0.);
			const FArcPath Path = MakeSinglePrimitivePath(Start, EArcPathPrimitive::TurnLeft, Radius * UE_DOUBLE_HALF_PI, Radius);
			const FVector2D Center = FArcPath::GetArcCenter(Path.Start, EArcPathPrimitive::TurnLeft, Radius);
			TArray<FVector2D> Points;
			TArray<int32> PrimitiveIndexPerPoint;
			Path.Tessellate(ArcPathChordTolerance, Points, PrimitiveIndexPerPoint);
			AITEST_TRUE("quarter circle needs several chords", Points.Num() >= 4);
			AITEST_TRUE("polyline ends at the arc end", Points.Last().Equals(Path.GetEnd().Location, ArcPathRoundingTolerance));
			for (int32 Index = 1; Index < Points.Num(); ++Index)
			{
				const FVector2D ChordMidpoint = 0.5 * (Points[Index - 1] + Points[Index]);
				const double Sagitta = Radius - FVector2D::Distance(ChordMidpoint, Center);
				AITEST_TRUE("chord midpoint stays within tolerance of the circle"
					, Sagitta >= -ArcPathRoundingTolerance && Sagitta <= ArcPathChordTolerance + ArcPathRoundingTolerance);
				AITEST_EQUAL("every point belongs to the only primitive", PrimitiveIndexPerPoint[Index], 0);
			}

			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathTessellateKeepsChordErrorUnderTolerance
		, "System.AI.NavDrivablePath.ArcPath.TessellateKeepsChordErrorUnderTolerance");

	struct FNavDrivablePathTest_ArcPathTessellateWithoutAToleranceReturnsTheEndPoints : FAITestBase
	{
		virtual bool InstantTest() override
		{
			GetTestRunner().AddExpectedMessage(TEXT("needs a positive chord tolerance"), ELogVerbosity::Warning);
			const double Radius = 10.;
			const FDirectedLocation2D Start(FVector2D(0., 0.), 0.);
			const FArcPath Path = MakeSinglePrimitivePath(Start, EArcPathPrimitive::TurnLeft, Radius * UE_DOUBLE_HALF_PI, Radius);
			TArray<FVector2D> Points;
			TArray<int32> PrimitiveIndexPerPoint;
			Path.Tessellate(0., Points, PrimitiveIndexPerPoint);
			AITEST_EQUAL("the start and the arc end alone", Points.Num(), 2);
			AITEST_TRUE("the polyline ends at the arc end", Points.Last().Equals(Path.GetEnd().Location, ArcPathRoundingTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathTessellateWithoutAToleranceReturnsTheEndPoints
		, "System.AI.NavDrivablePath.ArcPath.TessellateWithoutAToleranceReturnsTheEndPoints");

	struct FNavDrivablePathTest_ArcPathTessellateSplitsTheChordsAPredicateRejects : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const double Radius = 10.;
			constexpr double FloorTolerance = ArcPathChordTolerance / 16.;
			const FDirectedLocation2D Start(FVector2D(0., 0.), 0.);
			const FArcPath Path = MakeSinglePrimitivePath(Start, EArcPathPrimitive::TurnLeft, Radius * UE_DOUBLE_HALF_PI, Radius);
			const FVector2D Center = FArcPath::GetArcCenter(Path.Start, EArcPathPrimitive::TurnLeft, Radius);
			const auto SagittaOf = [Radius, &Center](const FVector2D& A, const FVector2D& B)
			{
				return Radius - FVector2D::Distance(0.5 * (A + B), Center);
			};

			// Every chord accepted: the plain tessellation.
			TArray<FVector2D> PlainPoints;
			TArray<int32> PlainIndices;
			Path.Tessellate(ArcPathChordTolerance, PlainPoints, PlainIndices);
			TArray<FVector2D> AcceptedPoints;
			TArray<int32> AcceptedIndices;
			const auto AcceptsEveryChord = [](const FVector2D&, const FVector2D&) { return true; };
			Path.Tessellate(ArcPathChordTolerance, FloorTolerance, AcceptsEveryChord, AcceptedPoints, AcceptedIndices);
			AITEST_EQUAL("an accepting predicate changes nothing", AcceptedPoints.Num(), PlainPoints.Num());

			// Every chord rejected: each splits until its sagitta is under the floor, and no further.
			TArray<FVector2D> SplitPoints;
			TArray<int32> SplitIndices;
			const auto RejectsEveryChord = [](const FVector2D&, const FVector2D&) { return false; };
			Path.Tessellate(ArcPathChordTolerance, FloorTolerance, RejectsEveryChord, SplitPoints, SplitIndices);
			AITEST_TRUE("a rejected chord splits", SplitPoints.Num() > PlainPoints.Num());
			AITEST_EQUAL("the indices follow the points", SplitIndices.Num(), SplitPoints.Num());
			AITEST_TRUE("the polyline ends at the arc end", SplitPoints.Last().Equals(Path.GetEnd().Location, ArcPathRoundingTolerance));
			for (int32 Index = 1; Index < SplitPoints.Num(); ++Index)
			{
				const double Sagitta = SagittaOf(SplitPoints[Index - 1], SplitPoints[Index]);
				AITEST_TRUE("a split chord stays within the floor of the circle", Sagitta <= FloorTolerance + ArcPathRoundingTolerance);
				// A chord under half the floor's length would have come from a split the floor forbids.
				AITEST_TRUE("no chord splits past the floor", Sagitta > 0.25 * FloorTolerance - ArcPathRoundingTolerance);
				AITEST_EQUAL("every point belongs to the only primitive", SplitIndices[Index], 0);
			}

			// A chord is accepted or split on its own: rejecting the chords over the first half of the turn leaves the second half plain.
			TArray<FVector2D> HalfPoints;
			TArray<int32> HalfIndices;
			const FVector2D ArcStart = Path.Start.Location;
			const FVector2D ArcEnd = Path.GetEnd().Location;
			const auto RejectsTheFirstHalf = [&ArcStart, &ArcEnd](const FVector2D& A, const FVector2D& B)
			{
				const FVector2D Midpoint = 0.5 * (A + B);
				return FVector2D::DistSquared(Midpoint, ArcEnd) < FVector2D::DistSquared(Midpoint, ArcStart);
			};

			Path.Tessellate(ArcPathChordTolerance, FloorTolerance, RejectsTheFirstHalf, HalfPoints, HalfIndices);
			AITEST_TRUE("the rejected half splits and the other does not"
				, HalfPoints.Num() > PlainPoints.Num() && HalfPoints.Num() < SplitPoints.Num());
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathTessellateSplitsTheChordsAPredicateRejects
		, "System.AI.NavDrivablePath.ArcPath.TessellateSplitsTheChordsAPredicateRejects");

	struct FNavDrivablePathTest_ArcPathTurnDirectionsMatchWorldHandedness : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Facing +X in world space (Z up), +Y is the agent's right; a right turn must end with a heading toward +Y.
			const double Radius = 10.;
			const FDirectedLocation2D Start(FVector2D(0., 0.), 0.);
			const FArcPath RightTurn = MakeSinglePrimitivePath(Start, EArcPathPrimitive::TurnRight, Radius * UE_DOUBLE_HALF_PI, Radius);
			const FDirectedLocation2D End = RightTurn.GetEnd();
			AITEST_TRUE("right turn ends facing +Y", End.GetDirection().Equals(FVector2D(0., 1.), ArcPathRoundingTolerance));
			AITEST_TRUE("right turn ends at the quarter-circle point", End.Location.Equals(FVector2D(Radius, Radius), ArcPathRoundingTolerance));

			const FArcPath LeftTurn = MakeSinglePrimitivePath(Start, EArcPathPrimitive::TurnLeft, Radius * UE_DOUBLE_HALF_PI, Radius);
			AITEST_TRUE("left turn ends facing -Y", LeftTurn.GetEnd().GetDirection().Equals(FVector2D(0., -1.), ArcPathRoundingTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathTurnDirectionsMatchWorldHandedness
		, "System.AI.NavDrivablePath.ArcPath.TurnDirectionsMatchWorldHandedness");

	struct FNavDrivablePathTest_ArcPathAppendMergesSameTypePrimitives : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FArcPath First = MakeSinglePrimitivePath(FDirectedLocation2D(FVector2D(0., 0.), 0.), EArcPathPrimitive::TurnRight, 1., 3.);
			FArcPath Second = MakeSinglePrimitivePath(First.GetEnd(), EArcPathPrimitive::TurnRight, 2., 3.);
			FArcPath::FPrimitive& Straight = Second.Primitives.AddDefaulted_GetRef();
			Straight.Type = EArcPathPrimitive::Straight;
			Straight.Length = 5.;
			const FDirectedLocation2D ExpectedEnd = Second.GetEnd();

			First.Append(Second);
			AITEST_EQUAL("the two arcs merged into one", First.Primitives.Num(), 2);
			AITEST_TRUE("merged arc length adds up", FMath::IsNearlyEqual(First.Primitives[0].Length, 3., ArcPathExactTolerance));
			AITEST_TRUE("appended path ends where the second one did"
				, First.GetEnd().Equals(ExpectedEnd, ArcPathRoundingTolerance, ArcPathRoundingTolerance));
			AITEST_TRUE("total length adds up", FMath::IsNearlyEqual(First.GetLength(), 8., ArcPathExactTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathAppendMergesSameTypePrimitives
		, "System.AI.NavDrivablePath.ArcPath.AppendMergesSameTypePrimitives");

	struct FNavDrivablePathTest_ArcPathAppendOntoEmptyTakesTheStart : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FArcPath Word = MakeSinglePrimitivePath(FDirectedLocation2D(FVector2D(7., -3.), 1.2), EArcPathPrimitive::Straight, 4., 0.);
			FArcPath Chain;
			Chain.Append(Word);
			AITEST_TRUE("empty chain adopts the appended start", Chain.Start.Equals(Word.Start, ArcPathExactTolerance, ArcPathExactTolerance));
			AITEST_TRUE("chain ends where the word ends", Chain.GetEnd().Equals(Word.GetEnd(), ArcPathRoundingTolerance, ArcPathRoundingTolerance));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathAppendOntoEmptyTakesTheStart
		, "System.AI.NavDrivablePath.ArcPath.AppendOntoEmptyTakesTheStart");

	/** The heading excursion, span and extra turn measure how far a path turns past its ends' need, which a loop split across its arcs shows. */
	struct FNavDrivablePathTest_ArcPathHeadingExcursionSpanAndExtraTurnMeasureLoops : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Each case: its turns, then the excursion, span and extra turn toward the path's own end heading, in degrees.
			struct FCase
			{
				const TCHAR* Name;
				TArray<double> TurnsInDegrees;
				double Excursion;
				double Span;
				double ExtraTurn;
			};

			const FCase Cases[] =
			{
				{ TEXT("a straight"), { 0. }, 0., 0., 0. },
				{ TEXT("a quarter turn right"), { 90. }, 90., 90., 0. },
				{ TEXT("a left turn past a quarter and back to it"), { -120., 0., 30. }, 120., 120., 30. },
				{ TEXT("a U-turn the short way"), { 180. }, 180., 180., 0. },
				{ TEXT("a lane change"), { 30., 0., -30. }, 30., 30., 30. },
				{ TEXT("a full circle"), { 360. }, 360., 360., 360. },
				{ TEXT("a figure-eight"), { 248.5, -266.4, 0., 44.6 }, 248.5, 266.4, 248.5 - 26.7 },
				{ TEXT("a circle split about the start heading"), { 140., -365., 315. }, 225., 365., 135. },
			};

			for (const FCase& Case : Cases)
			{
				const FArcPath Path = MakeArcPathTestTurns(30., Case.TurnsInDegrees);
				const double Excursion = FMath::RadiansToDegrees(Path.GetLargestHeadingExcursion());
				const double Span = FMath::RadiansToDegrees(Path.GetHeadingSpan());
				const double ExtraTurn = FMath::RadiansToDegrees(Path.GetExtraTurn(Path.GetEnd().GetHeadingInRadians()));
				AITEST_INFO(FString::Printf(TEXT("%ls: excursion %.3f, span %.3f, extra turn %.3f"), Case.Name, Excursion, Span, ExtraTurn));
				AITEST_TRUE("the excursion is the largest heading change from the start", FMath::IsNearlyEqual(Excursion, Case.Excursion, ArcPathTurnToleranceInDegrees));
				AITEST_TRUE("the span is the highest less the lowest heading change", FMath::IsNearlyEqual(Span, Case.Span, ArcPathTurnToleranceInDegrees));
				AITEST_TRUE("the extra turn is the excursion past the least turn to the end heading", FMath::IsNearlyEqual(ExtraTurn, Case.ExtraTurn, ArcPathTurnToleranceInDegrees));
			}

			// The extra turn reads the goal heading it is given: a quarter turn right toward a goal that needed none turns 90 extra.
			const FArcPath QuarterTurn = MakeArcPathTestTurns(0., { 90. });
			AITEST_TRUE("toward a goal facing the start's way, a quarter turn is all extra", FMath::IsNearlyEqual(QuarterTurn.GetExtraTurn(0.), UE_DOUBLE_HALF_PI, ArcPathRoundingTolerance));
			AITEST_TRUE("... and toward one facing back, less than none", QuarterTurn.GetExtraTurn(UE_DOUBLE_PI) < 0.);

			// The chain check: off by default, then past the extra turn or at a full span.
			const FNavDrivablePathPlanParams Off;
			AITEST_TRUE("the chain check is off by default", Off.MaxChainExtraTurnInDegrees == 0.f && !Off.IsLoopChain(UE_DOUBLE_TWO_PI * 2., UE_DOUBLE_TWO_PI * 2.));
			FNavDrivablePathPlanParams Params;
			Params.MaxChainExtraTurnInDegrees = 180.f;
			const auto IsLoop = [&Params](const FArcPath& Path)
			{
				return Params.IsLoopChain(Path.GetExtraTurn(Path.GetEnd().GetHeadingInRadians()), Path.GetHeadingSpan());
			};

			AITEST_FALSE("a U-turn the short way is no loop", IsLoop(MakeArcPathTestTurns(0., { 180. })));
			AITEST_FALSE("nor a lane change", IsLoop(MakeArcPathTestTurns(0., { 30., 0., -30. })));
			AITEST_TRUE("a full circle is one", IsLoop(MakeArcPathTestTurns(0., { 360. })));
			AITEST_TRUE("so is the figure-eight, 222 extra", IsLoop(MakeArcPathTestTurns(0., { 248.5, -266.4, 0., 44.6 })));
			AITEST_TRUE("and the circle split about the start heading, 135 extra but over a full span", IsLoop(MakeArcPathTestTurns(0., { 140., -365., 315. })));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathHeadingExcursionSpanAndExtraTurnMeasureLoops
		, "System.AI.NavDrivablePath.ArcPath.HeadingExcursionSpanAndExtraTurnMeasureLoops");

	/** The chain check judges how far a path turns, not whether it crosses its own track, which a path a car drives well may do. */
	struct FNavDrivablePathTest_ArcPathChainCheckJudgesTurningNotCrossings : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A 200 degree turn between two straights of 7 radii: the second straight comes back across the first, about 5.7 radii before the
			// turn, yet the path turns only 40 past the 160 its ends need, and its heading spans less than a full turn.
			constexpr double StraightLength = 7. * ArcPathTurnRadius;
			constexpr double TurnInDegrees = 200.;
			FArcPath Path;
			Path.Start = FDirectedLocation2D(FVector2D(0., 0.), 0.);
			const auto AddPrimitive = [&Path](const EArcPathPrimitive Type, const double Length, const double Radius)
			{
				FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
				Primitive.Type = Type;
				Primitive.Length = Length;
				Primitive.Radius = Radius;
			};

			AddPrimitive(EArcPathPrimitive::Straight, StraightLength, 0.);
			AddPrimitive(EArcPathPrimitive::TurnRight, ArcPathTurnRadius * FMath::DegreesToRadians(TurnInDegrees), ArcPathTurnRadius);
			AddPrimitive(EArcPathPrimitive::Straight, StraightLength, 0.);

			const FDirectedLocation2D TurnStart = FArcPath::Advance(Path.Start, Path.Primitives[0]);
			const FDirectedLocation2D TurnEnd = FArcPath::Advance(TurnStart, Path.Primitives[1]);
			const FDirectedLocation2D End = FArcPath::Advance(TurnEnd, Path.Primitives[2]);
			double ParameterIn = 0.;
			double ParameterOut = 0.;
			AITEST_TRUE("the straight out of the turn crosses the straight into it"
				, Planar::DoSegmentsIntersect(Path.Start.Location, TurnStart.Location, TurnEnd.Location, End.Location, ParameterIn, ParameterOut));

			const double ExtraTurn = Path.GetExtraTurn(End.GetHeadingInRadians());
			const double Span = Path.GetHeadingSpan();
			AITEST_TRUE("... yet it turns 40 past its ends' need"
				, FMath::IsNearlyEqual(FMath::RadiansToDegrees(ExtraTurn), TurnInDegrees - (360. - TurnInDegrees), ArcPathTurnToleranceInDegrees));
			AITEST_TRUE("... over a heading span of the turn alone", FMath::IsNearlyEqual(FMath::RadiansToDegrees(Span), TurnInDegrees, ArcPathTurnToleranceInDegrees));

			FNavDrivablePathPlanParams Params;
			Params.MaxChainExtraTurnInDegrees = 180.f;
			AITEST_FALSE("... so the chain check at 180 passes it", Params.IsLoopChain(ExtraTurn, Span));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathChainCheckJudgesTurningNotCrossings
		, "System.AI.NavDrivablePath.ArcPath.ChainCheckJudgesTurningNotCrossings");

	/** A heading span of a full turn fails the chain check even when the sum of its arcs rounds to just under 2 pi. */
	struct FNavDrivablePathTest_ArcPathFullSpanRoundedBelowAFullTurnIsALoop : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Arcs of 90 right, 45 left and 315 left span 360 degrees and turn 180 past the 90 their ends need. At a radius of 400 their
			// summed headings round to 2 pi less about 1e-15.
			constexpr double Radius = 400.;
			FArcPath Path;
			Path.Start = FDirectedLocation2D(FVector2D(0., 0.), 0.);
			for (const double TurnInDegrees : { 90., -45., -315. })
			{
				FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
				Primitive.Type = TurnInDegrees > 0. ? EArcPathPrimitive::TurnRight : EArcPathPrimitive::TurnLeft;
				Primitive.Radius = Radius;
				Primitive.Length = FMath::DegreesToRadians(FMath::Abs(TurnInDegrees)) * Radius;
			}

			const double Span = Path.GetHeadingSpan();
			AITEST_INFO(FString::Printf(TEXT("the span is 2 pi %+.3e"), Span - UE_DOUBLE_TWO_PI));
			AITEST_TRUE("the span is a full turn, to rounding", FMath::IsNearlyEqual(Span, UE_DOUBLE_TWO_PI, ArcPathRoundingTolerance));
			AITEST_TRUE("... rounded just under it", Span < UE_DOUBLE_TWO_PI);

			// A limit above the extra turn, so only the span can fail the path.
			FNavDrivablePathPlanParams Params;
			Params.MaxChainExtraTurnInDegrees = 200.f;
			const double ExtraTurn = Path.GetExtraTurn(FMath::DegreesToRadians(90.));
			AITEST_TRUE("the extra turn is under the limit", ExtraTurn < FMath::DegreesToRadians(static_cast<double>(Params.MaxChainExtraTurnInDegrees)));
			AITEST_TRUE("the chain check fails it", Params.IsLoopChain(ExtraTurn, Span));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathFullSpanRoundedBelowAFullTurnIsALoop
		, "System.AI.NavDrivablePath.ArcPath.FullSpanRoundedBelowAFullTurnIsALoop");

	/** Against its route, a path turns past what the route's own corners turn; a circle the route does not make still fails the chain check. */
	struct FNavDrivablePathTest_ArcPathTurnAlongRouteDiscountsTheRoutesCorners : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FNavDrivablePathPlanParams Params;
			Params.MaxChainExtraTurnInDegrees = 180.f;

			// Round a block: from its ends alone the route's own 360 degrees is all extra, a full span, and the check fails the path.
			TArray<FVector2D> Route;
			const FArcPath Block = MakeArcPathRoundABlock({}, Route);
			const double GoalHeading = Block.GetEnd().GetHeadingInRadians();
			AITEST_TRUE("from its ends alone, the drive round the block turns a full circle extra"
				, FMath::IsNearlyEqual(FMath::RadiansToDegrees(Block.GetExtraTurn(GoalHeading)), 360., ArcPathTurnToleranceInDegrees));
			AITEST_TRUE("... and fails the chain check", Params.IsLoopChain(Block.GetExtraTurn(GoalHeading), Block.GetHeadingSpan()));

			// Against its route it turns no more than a corner's transient either way, and passes.
			const FArcPath::FTurnAlongRoute Along = Block.GetTurnAlongRoute(Route, GoalHeading);
			AITEST_INFO(FString::Printf(TEXT("against its route: excursion %.3f, span %.3f, least turn %.3f, extra turn %.3f")
				, FMath::RadiansToDegrees(Along.LargestExcursion), FMath::RadiansToDegrees(Along.HeadingSpan), FMath::RadiansToDegrees(Along.LeastTurn)
				, FMath::RadiansToDegrees(Along.GetExtraTurn())));
			AITEST_TRUE("against its route, the goal needs no turn past the route's", FMath::RadiansToDegrees(Along.LeastTurn) < ArcPathTurnToleranceInDegrees);
			AITEST_TRUE("... the path turns no more than a corner's transient"
				, FMath::RadiansToDegrees(Along.LargestExcursion) <= ArcPathCornerTransientInDegrees + ArcPathTurnToleranceInDegrees);
			// Its own heading spans the route's full turn, less the quarter turn the route winds past three quarters: 270.
			AITEST_TRUE("... over a span of its own 360 less what the route lends it"
				, FMath::IsNearlyEqual(FMath::RadiansToDegrees(Along.HeadingSpan), 270., ArcPathTurnToleranceInDegrees));
			AITEST_FALSE("... so it passes the chain check", Along.IsLoop(Params));

			// A full circle on the second side turns a circle past the route, less at most a corner's transient.
			const FArcPath Circled = MakeArcPathRoundABlock({ 360. }, Route);
			const FArcPath::FTurnAlongRoute CircledAlong = Circled.GetTurnAlongRoute(Route, Circled.GetEnd().GetHeadingInRadians());
			AITEST_TRUE("a circle driven on the way round turns a circle extra against the route"
				, FMath::RadiansToDegrees(CircledAlong.GetExtraTurn()) >= 360. - ArcPathCornerTransientInDegrees);
			AITEST_TRUE("... and fails the chain check", Params.IsLoopChain(CircledAlong.GetExtraTurn(), CircledAlong.HeadingSpan));

			// A circle split evenly about the route's heading turns only 180 extra, but spans a full turn, and fails.
			const FArcPath Split = MakeArcPathRoundABlock({ -180., 360., -180. }, Route);
			const FArcPath::FTurnAlongRoute SplitAlong = Split.GetTurnAlongRoute(Route, Split.GetEnd().GetHeadingInRadians());
			AITEST_INFO(FString::Printf(TEXT("the split circle: extra turn %.3f, span %.3f"), FMath::RadiansToDegrees(SplitAlong.GetExtraTurn())
				, FMath::RadiansToDegrees(SplitAlong.HeadingSpan)));
			AITEST_TRUE("a circle split about the route's heading turns no more than the limit extra"
				, SplitAlong.GetExtraTurn() <= FMath::DegreesToRadians(static_cast<double>(Params.MaxChainExtraTurnInDegrees)) + ArcPathRoundingTolerance);
			AITEST_TRUE("... spans a full turn", FMath::IsNearlyEqual(FMath::RadiansToDegrees(SplitAlong.HeadingSpan), 360., ArcPathTurnToleranceInDegrees));
			AITEST_TRUE("... and fails the chain check", Params.IsLoopChain(SplitAlong.GetExtraTurn(), SplitAlong.HeadingSpan));

			// A circle split inside a corner's quarter turn: measured partly against each leg it spans less than a full turn, but its own
			// heading spans one, and the route, which winds a quarter turn, lends it nothing.
			TArray<FVector2D> CornerRoute;
			const FArcPath Straddling = MakeArcPathCorner({ -180., 360., -180. }, CornerRoute);
			const FArcPath::FTurnAlongRoute StraddlingAlong = Straddling.GetTurnAlongRoute(CornerRoute, Straddling.GetEnd().GetHeadingInRadians());
			AITEST_INFO(FString::Printf(TEXT("the circle at the corner: extra turn %.3f, span %.3f"), FMath::RadiansToDegrees(StraddlingAlong.GetExtraTurn())
				, FMath::RadiansToDegrees(StraddlingAlong.HeadingSpan)));
			AITEST_TRUE("a circle split inside a corner spans a full turn", FMath::IsNearlyEqual(FMath::RadiansToDegrees(StraddlingAlong.HeadingSpan), 360., ArcPathTurnToleranceInDegrees));
			AITEST_TRUE("... and fails the chain check", StraddlingAlong.IsLoop(Params));
			const FArcPath PlainCorner = MakeArcPathCorner({}, CornerRoute);
			AITEST_FALSE("the same corner without the circle passes", PlainCorner.GetTurnAlongRoute(CornerRoute, PlainCorner.GetEnd().GetHeadingInRadians()).IsLoop(Params));

			// A route into a dead end and back along itself: the U-turn there turns no more than the route, whichever way it goes. Both legs
			// lie on the route's line, so the samples on the way back tie and take the return leg by their heading.
			for (const double UTurnInDegrees : { 180., -180. })
			{
				const FArcPath DeadEnd = MakeArcPathTestTurns(0., { 0., UTurnInDegrees, 0. });
				const FVector2D Turnaround = FArcPath::Advance(DeadEnd.Start, DeadEnd.Primitives[0]).Location + ArcPathTurnRadius * FVector2D(1., 0.);
				const FVector2D DeadEndRoute[3] = { DeadEnd.Start.Location, Turnaround, DeadEnd.Start.Location };
				const FArcPath::FTurnAlongRoute DeadEndAlong = DeadEnd.GetTurnAlongRoute(DeadEndRoute, DeadEnd.GetEnd().GetHeadingInRadians());
				AITEST_INFO(FString::Printf(TEXT("a U-turn of %.0f in a dead end: extra turn %.3f, span %.3f, least turn %.3f"), UTurnInDegrees
					, FMath::RadiansToDegrees(DeadEndAlong.GetExtraTurn()), FMath::RadiansToDegrees(DeadEndAlong.HeadingSpan)
					, FMath::RadiansToDegrees(DeadEndAlong.LeastTurn)));
				AITEST_TRUE("a U-turn at a dead end reaches the return leg: the goal needs no turn past the route's"
					, FMath::RadiansToDegrees(DeadEndAlong.LeastTurn) < ArcPathTurnToleranceInDegrees);
				AITEST_TRUE("... it turns no more than the U-turn's transient past its route and ends' need"
					, FMath::RadiansToDegrees(DeadEndAlong.GetExtraTurn()) <= ArcPathUTurnTransientInDegrees + ArcPathTurnToleranceInDegrees);
				AITEST_FALSE("... and passes the chain check", DeadEndAlong.IsLoop(Params));
			}

			// A route that retraces itself twice, out, back past the start and out again, driven with two U-turns the same way: each one is
			// the route's, so the path turns no more than a U-turn's transient against it, and its full turn spans what the route lends it.
			for (const double UTurnInDegrees : { 180., -180. })
			{
				const FArcPath Retrace = MakeArcPathTestTurns(0., { 0., UTurnInDegrees, 0., 0., UTurnInDegrees, 0. });
				const FVector2D FarTurnaround = FArcPath::Advance(Retrace.Start, Retrace.Primitives[0]).Location + ArcPathTurnRadius * FVector2D(1., 0.);
				FDirectedLocation2D SecondUTurnStart = Retrace.Start;
				for (int32 Index = 0; Index < 4; ++Index)
				{
					SecondUTurnStart = FArcPath::Advance(SecondUTurnStart, Retrace.Primitives[Index]);
				}

				const FVector2D NearTurnaround(SecondUTurnStart.Location.X - ArcPathTurnRadius, 0.);
				const FVector2D RetraceRoute[4] = { Retrace.Start.Location, FarTurnaround, NearTurnaround, Retrace.GetEnd().Location };
				const FArcPath::FTurnAlongRoute RetraceAlong = Retrace.GetTurnAlongRoute(RetraceRoute, Retrace.GetEnd().GetHeadingInRadians());
				AITEST_INFO(FString::Printf(TEXT("two U-turns of %.0f on a route that retraces itself twice: extra turn %.3f, span %.3f, least turn %.3f")
					, UTurnInDegrees, FMath::RadiansToDegrees(RetraceAlong.GetExtraTurn()), FMath::RadiansToDegrees(RetraceAlong.HeadingSpan)
					, FMath::RadiansToDegrees(RetraceAlong.LeastTurn)));
				AITEST_TRUE("two U-turns on a route that retraces itself reach its last leg: the goal needs no turn past the route's"
					, FMath::RadiansToDegrees(RetraceAlong.LeastTurn) < ArcPathTurnToleranceInDegrees);
				AITEST_TRUE("... they turn no more than a U-turn's transient past their route and ends' need"
					, FMath::RadiansToDegrees(RetraceAlong.GetExtraTurn()) <= ArcPathUTurnTransientInDegrees + ArcPathTurnToleranceInDegrees);
				AITEST_TRUE("... over a span of their own 360 less what the route lends them"
					, FMath::IsNearlyEqual(FMath::RadiansToDegrees(RetraceAlong.HeadingSpan), 270., ArcPathTurnToleranceInDegrees));
				AITEST_FALSE("... and pass the chain check", RetraceAlong.IsLoop(Params));
			}

			// A route of two points has no corners: the measures are the path's own.
			const FArcPath FigureEight = MakeArcPathTestTurns(0., { 248.5, -266.4, 0., 44.6 });
			const double FigureEightGoal = FigureEight.GetEnd().GetHeadingInRadians();
			const FVector2D Ends[2] = { FigureEight.Start.Location, FigureEight.GetEnd().Location };
			const FArcPath::FTurnAlongRoute Plain = FigureEight.GetTurnAlongRoute(Ends, FigureEightGoal);
			AITEST_TRUE("on a route without corners, the excursion, span and extra turn are the path's own"
				, Plain.LargestExcursion == FigureEight.GetLargestHeadingExcursion() && Plain.HeadingSpan == FigureEight.GetHeadingSpan()
					&& Plain.GetExtraTurn() == FigureEight.GetExtraTurn(FigureEightGoal));
			return true;
		}
	};

	IMPLEMENT_AI_INSTANT_TEST(FNavDrivablePathTest_ArcPathTurnAlongRouteDiscountsTheRoutesCorners
		, "System.AI.NavDrivablePath.ArcPath.TurnAlongRouteDiscountsTheRoutesCorners");
}
