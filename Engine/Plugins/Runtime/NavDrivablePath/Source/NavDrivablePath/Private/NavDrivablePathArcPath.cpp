// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavDrivablePathArcPath.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "NavDrivablePathModule.h"

namespace UE::NavDrivablePath
{
	namespace
	{
		/** +1 for a turn that increases the heading angle, -1 for the other turn, 0 for a straight. */
		double GetTurnSign(const EArcPathPrimitive Type)
		{
			switch (Type)
			{
			case EArcPathPrimitive::TurnRight:
				return 1.;
			case EArcPathPrimitive::TurnLeft:
				return -1.;
			default:
				return 0.;
			}
		}

		/** A route leg shorter than this has no direction, so it turns nothing. */
		constexpr double DegenerateRouteLegLength = UE_DOUBLE_SMALL_NUMBER;

		/** Spacing of GetTurnAlongRoute's samples, in the path's least arc radius: several per quarter turn. */
		constexpr double RouteSampleSpacingInRadii = 0.25;

		/** How far along the route past the end of a sample's segment the next sample may move, in sample spacings. */
		constexpr double RouteLookAheadInSamples = 8.;

		/** A route corner that turns within this of a half turn reverses, in radians: its side is the path's. */
		constexpr double RouteReversalTolerance = UE_KINDA_SMALL_NUMBER;

		/** Two route segments whose distances from a sample differ by at most this, in sample spacings, tie: a route that retraces itself lies on itself. */
		constexpr double RouteTieToleranceInSamples = 1e-6;

		/** Span of a route's turning past which the route lends the path's own heading span the rest, in radians: three quarters of a turn. */
		constexpr double RouteSpanLentPastInRadians = 1.5 * UE_DOUBLE_PI;
	}

	double FArcPath::GetLength() const
	{
		double Length = 0.;
		for (const FPrimitive& Primitive : Primitives)
		{
			Length += Primitive.Length;
		}

		return Length;
	}

	FDirectedLocation2D FArcPath::GetEnd() const
	{
		FDirectedLocation2D State = Start;
		for (const FPrimitive& Primitive : Primitives)
		{
			State = Advance(State, Primitive);
		}

		return State;
	}

	FDirectedLocation2D FArcPath::GetDirectedLocationAtDistance(const double Distance) const
	{
		double Remaining = FMath::Clamp(Distance, 0., GetLength());
		FDirectedLocation2D State = Start;
		for (const FPrimitive& Primitive : Primitives)
		{
			if (Remaining <= Primitive.Length)
			{
				return Advance(State, Primitive, Remaining);
			}

			Remaining -= Primitive.Length;
			State = Advance(State, Primitive);
		}

		return State;
	}

	FDirectedLocation2D FArcPath::Advance(const FDirectedLocation2D& State, const FPrimitive& Primitive, const double Length)
	{
		// A turn without the positive radius the contract requires advances as a straight instead of dividing by it.
		if (Primitive.Type == EArcPathPrimitive::Straight || !(Primitive.Radius > 0.))
		{
			return State.MovedForward(Length);
		}

		const double Sign = GetTurnSign(Primitive.Type);
		const FVector2D Center = GetArcCenter(State, Primitive.Type, Primitive.Radius);
		const double Heading = State.GetHeadingInRadians() + Sign * Length / Primitive.Radius;
		const FVector2D EndDirection(FMath::Cos(Heading), FMath::Sin(Heading));
		return FDirectedLocation2D(Center + Sign * Primitive.Radius * Planar::LeftOf(EndDirection), Heading, EndDirection);
	}

	FVector2D FArcPath::GetArcCenter(const FDirectedLocation2D& State, const EArcPathPrimitive Type, const double Radius)
	{
		// The center lies on the inside of the turn: to the driver's right for a right turn, whose sign is positive, so against the driver's left.
		const double Sign = GetTurnSign(Type);
		return State.Location - Sign * Radius * Planar::LeftOf(State.GetDirection());
	}

	FArcPath::FPrimitiveGeometry::FPrimitiveGeometry(const FDirectedLocation2D& State, const FPrimitive& Primitive)
		// A turn without the positive radius the contract requires is traced as a straight, as Advance drives it, instead of dividing by it.
		: bIsStraight(Primitive.Type == EArcPathPrimitive::Straight || !(Primitive.Radius > 0.))
		, Start(State.Location)
	{
		if (bIsStraight)
		{
			End = State.MovedForward(Primitive.Length);
			Bounds = Planar::GetSegmentBounds(Start, End.Location);
			return;
		}

		const double Sign = GetTurnSign(Primitive.Type);
		Arc.Center = GetArcCenter(State, Primitive.Type, Primitive.Radius);
		Arc.Radius = Primitive.Radius;
		// The start lies at Sign * Radius * LeftOf(State.GetDirection()) from the center, which is the direction at angle
		// State.GetHeadingInRadians() - Sign * pi / 2.
		Arc.StartAngle = Planar::WrapToPi(State.GetHeadingInRadians() - Sign * UE_DOUBLE_HALF_PI);
		Arc.SweepAngle = Sign * Primitive.Length / Primitive.Radius;
		Arc.Start = Start;
		const double EndHeading = State.GetHeadingInRadians() + Arc.SweepAngle;
		const FVector2D EndDirection(FMath::Cos(EndHeading), FMath::Sin(EndHeading));
		Arc.End = Arc.Center + Sign * Primitive.Radius * Planar::LeftOf(EndDirection);
		End = FDirectedLocation2D(Arc.End, EndHeading, EndDirection);
		Bounds = Planar::GetArcBounds(Arc);
	}

	FBox2D FArcPath::GetBounds() const
	{
		FBox2D Bounds(ForceInit);
		FDirectedLocation2D State = Start;
		Bounds += State.Location;
		for (const FPrimitive& Primitive : Primitives)
		{
			const FPrimitiveGeometry Geometry(State, Primitive);
			Bounds += Geometry.Bounds;
			State = Geometry.End;
		}

		return Bounds;
	}

	double FArcPath::GetLargestHeadingExcursion() const
	{
		double Heading = 0.;
		double Largest = 0.;
		for (const FPrimitive& Primitive : Primitives)
		{
			if (Primitive.Radius > 0.)
			{
				Heading += GetTurnSign(Primitive.Type) * Primitive.Length / Primitive.Radius;
				Largest = FMath::Max(Largest, FMath::Abs(Heading));
			}
		}

		return Largest;
	}

	double FArcPath::GetHeadingSpan() const
	{
		double Heading = 0.;
		double Lowest = 0.;
		double Highest = 0.;
		for (const FPrimitive& Primitive : Primitives)
		{
			if (Primitive.Radius > 0.)
			{
				Heading += GetTurnSign(Primitive.Type) * Primitive.Length / Primitive.Radius;
				Lowest = FMath::Min(Lowest, Heading);
				Highest = FMath::Max(Highest, Heading);
			}
		}

		return Highest - Lowest;
	}

	double FArcPath::GetExtraTurn(const double GoalHeadingInRadians) const
	{
		const double LeastTurn = FMath::Abs(Planar::WrapToPi(GoalHeadingInRadians - Start.GetHeadingInRadians()));
		return GetLargestHeadingExcursion() - LeastTurn;
	}

	FArcPath::FTurnAlongRoute FArcPath::GetTurnAlongRoute(const TConstArrayView<FVector2D> Route, const double GoalHeadingInRadians) const
	{
		FTurnAlongRoute Turn;
		const int32 NumSegments = FMath::Max(Route.Num() - 1, 0);
		const double PathLength = GetLength();
		if (NumSegments < 2 || PathLength <= 0.)
		{
			Turn.LargestExcursion = GetLargestHeadingExcursion();
			Turn.HeadingSpan = GetHeadingSpan();
			Turn.LeastTurn = FMath::Abs(Planar::WrapToPi(GoalHeadingInRadians - Start.GetHeadingInRadians()));
			return Turn;
		}

		// The turn of the corner each segment starts at, from the last leg with a direction (0 for the first leg and a degenerate one).
		TArray<double, TInlineAllocator<16>> CornerTurns;
		TArray<double, TInlineAllocator<16>> SegmentEndArcLengths;
		CornerTurns.Reserve(NumSegments);
		SegmentEndArcLengths.Reserve(NumSegments);
		FVector2D PreviousDirection = FVector2D::ZeroVector;
		double RouteArcLength = 0.;
		for (int32 Segment = 0; Segment < NumSegments; ++Segment)
		{
			const FVector2D Delta = Route[Segment + 1] - Route[Segment];
			const double LegLength = Delta.Size();
			double CornerTurn = 0.;
			if (LegLength > DegenerateRouteLegLength)
			{
				const FVector2D Direction = Delta / LegLength;
				if (!PreviousDirection.IsZero())
				{
					CornerTurn = FMath::Atan2(FVector2D::CrossProduct(PreviousDirection, Direction), FVector2D::DotProduct(PreviousDirection, Direction));
				}

				PreviousDirection = Direction;
			}

			RouteArcLength += LegLength;
			CornerTurns.Add(CornerTurn);
			SegmentEndArcLengths.Add(RouteArcLength);
		}

		double LeastRadius = TNumericLimits<double>::Max();
		for (const FPrimitive& Primitive : Primitives)
		{
			if (Primitive.Radius > 0.)
			{
				LeastRadius = FMath::Min(LeastRadius, Primitive.Radius);
			}
		}

		const double SampleSpacing = FMath::Max(LeastRadius < TNumericLimits<double>::Max() ? RouteSampleSpacingInRadii * LeastRadius : PathLength
			, PathLength / MaxRouteSamples);
		const double LookAhead = RouteLookAheadInSamples * SampleSpacing;
		const double TieTolerance = RouteTieToleranceInSamples * SampleSpacing;

		// The turn of the corner segment Next starts at, for a sample of Heading on a route turned TurnBefore up to it. A route that
		// reverses turns no side of its own: it takes the side the path has turned to.
		const auto GetCornerTurn = [&CornerTurns](const int32 Next, const double Heading, const double TurnBefore)
		{
			return FMath::Abs(CornerTurns[Next]) >= UE_DOUBLE_PI - RouteReversalTolerance
				? (Heading >= TurnBefore ? UE_DOUBLE_PI : -UE_DOUBLE_PI)
				: CornerTurns[Next];
		};

		// Each sample moves to the nearest route segment within the look-ahead, never back, so a route that comes past itself again
		// keeps a sample on the part of it the path has reached. RouteTurn is the route's turning on that segment, from its first leg.
		int32 Segment = 0;
		double RouteTurn = 0.;
		double RouteLowest = 0.;
		double RouteHighest = 0.;
		double AgainstLowest = 0.;
		double AgainstHighest = 0.;
		double OwnLowest = 0.;
		double OwnHighest = 0.;
		const auto AddSample = [&](const FVector2D& Location, const double Heading)
		{
			double NearestDistanceSquared = FVector2D::DistSquared(Location, FMath::ClosestPointOnSegment2D(Location, Route[Segment], Route[Segment + 1]));
			const double LookAheadEnd = SegmentEndArcLengths[Segment] + LookAhead;
			int32 Nearest = Segment;
			double NearestTurn = RouteTurn;
			double NextTurn = RouteTurn;
			for (int32 Next = Segment + 1; Next < NumSegments && SegmentEndArcLengths[Next - 1] <= LookAheadEnd; ++Next)
			{
				NextTurn += GetCornerTurn(Next, Heading, NextTurn);
				const double DistanceSquared = FVector2D::DistSquared(Location, FMath::ClosestPointOnSegment2D(Location, Route[Next], Route[Next + 1]));
				// Segments the route reverses between tie where it retraces itself; the sample is on the one whose turning its heading follows.
				// Any other tie keeps the earlier segment, so a corner's legs switch where they always did.
				const bool bRetraceTie = FMath::Abs(NextTurn - NearestTurn) >= UE_DOUBLE_PI - RouteReversalTolerance
					&& FMath::IsNearlyEqual(FMath::Sqrt(DistanceSquared), FMath::Sqrt(NearestDistanceSquared), TieTolerance);
				const bool bNearer = bRetraceTie
					? FMath::Abs(Planar::WrapToPi(Heading - NextTurn)) < FMath::Abs(Planar::WrapToPi(Heading - NearestTurn))
					: DistanceSquared < NearestDistanceSquared;
				if (bNearer)
				{
					NearestDistanceSquared = DistanceSquared;
					Nearest = Next;
					NearestTurn = NextTurn;
				}
			}

			for (int32 Next = Segment + 1; Next <= Nearest; ++Next)
			{
				RouteTurn += GetCornerTurn(Next, Heading, RouteTurn);
				RouteLowest = FMath::Min(RouteLowest, RouteTurn);
				RouteHighest = FMath::Max(RouteHighest, RouteTurn);
			}

			Segment = Nearest;
			const double Against = Heading - RouteTurn;
			Turn.LargestExcursion = FMath::Max(Turn.LargestExcursion, FMath::Abs(Against));
			AgainstLowest = FMath::Min(AgainstLowest, Against);
			AgainstHighest = FMath::Max(AgainstHighest, Against);
			OwnLowest = FMath::Min(OwnLowest, Heading);
			OwnHighest = FMath::Max(OwnHighest, Heading);
		};

		AddSample(Start.Location, 0.);
		FDirectedLocation2D State = Start;
		double Heading = 0.;
		for (const FPrimitive& Primitive : Primitives)
		{
			const double HeadingRate = Primitive.Radius > 0. ? GetTurnSign(Primitive.Type) / Primitive.Radius : 0.;
			const int32 NumSteps = FMath::Max(1, FMath::CeilToInt32(Primitive.Length / SampleSpacing));
			for (int32 Step = 1; Step <= NumSteps; ++Step)
			{
				const double Distance = Primitive.Length * Step / NumSteps;
				AddSample(Advance(State, Primitive, Distance).Location, Heading + HeadingRate * Distance);
			}

			Heading += HeadingRate * Primitive.Length;
			State = Advance(State, Primitive);
		}

		// Against the route, a loop that straddles a corner is measured partly against each leg and spans less than a full turn. The path's
		// own span still fails it, less only what a route that winds past three quarters of a turn spans beyond that.
		const double LentSpan = FMath::Max(0., RouteHighest - RouteLowest - RouteSpanLentPastInRadians);
		Turn.HeadingSpan = FMath::Max(AgainstHighest - AgainstLowest, OwnHighest - OwnLowest - LentSpan);
		// The least turn reads the route's turning where the last sample is, which a path that never reached the last segment leaves short.
		Turn.LeastTurn = FMath::Abs(Planar::WrapToPi(GoalHeadingInRadians - Start.GetHeadingInRadians() - RouteTurn));
		return Turn;
	}

	namespace
	{
		/** Returns the arc length of a chord with the given sagitta on a circle of Radius; a half circle when the sagitta reaches the radius. */
		double ChordLengthForSagitta(const double Sagitta, const double Radius)
		{
			// A chord of angular step A on a circle of radius R has sagitta R * (1 - cos(A / 2)).
			const double Ratio = FMath::Clamp(1. - Sagitta / Radius, -1., 1.);
			return Radius * 2. * FMath::Acos(Ratio);
		}

		/** Splits a stretch at most this many times in a row: a radius so large that the floor's chord rounds to nothing stops here. */
		constexpr int32 MaxSplitDepth = 16;

		/**
		 * Appends the end of the arc stretch from FromLength to ToLength along Primitive, or the ends of its two halves when AcceptsChord
		 * rejects the stretch's chord and the stretch is longer than MinChordLength. OutPoints.Last() is the stretch's start.
		 */
		void AppendChords(const FDirectedLocation2D& State
			, const FArcPath::FPrimitive& Primitive
			, const int32 PrimitiveIndex
			, const double FromLength
			, const double ToLength
			, const double MinChordLength
			, const TFunctionRef<bool(const FVector2D& A, const FVector2D& B)> AcceptsChord
			, const int32 Depth
			, TArray<FVector2D>& OutPoints
			, TArray<int32>& OutPrimitiveIndexPerPoint)
		{
			const FVector2D End = FArcPath::Advance(State, Primitive, ToLength).Location;
			if (Depth < MaxSplitDepth && ToLength - FromLength > MinChordLength && !AcceptsChord(OutPoints.Last(), End))
			{
				const double MidLength = 0.5 * (FromLength + ToLength);
				AppendChords(State, Primitive, PrimitiveIndex, FromLength, MidLength, MinChordLength, AcceptsChord, Depth + 1, OutPoints
					, OutPrimitiveIndexPerPoint);
				AppendChords(State, Primitive, PrimitiveIndex, MidLength, ToLength, MinChordLength, AcceptsChord, Depth + 1, OutPoints
					, OutPrimitiveIndexPerPoint);
				return;
			}

			OutPoints.Add(End);
			OutPrimitiveIndexPerPoint.Add(PrimitiveIndex);
		}
	}

	void FArcPath::Tessellate(const double ChordTolerance, TArray<FVector2D>& OutPoints, TArray<int32>& OutPrimitiveIndexPerPoint) const
	{
		const auto AcceptsEveryChord = [](const FVector2D&, const FVector2D&) { return true; };
		Tessellate(ChordTolerance, FMath::Max(ChordTolerance, UE_DOUBLE_SMALL_NUMBER), AcceptsEveryChord, OutPoints, OutPrimitiveIndexPerPoint);
	}

	void FArcPath::Tessellate(const double ChordTolerance
		, const double MinChordTolerance
		, const TFunctionRef<bool(const FVector2D& A, const FVector2D& B)> AcceptsChord
		, TArray<FVector2D>& OutPoints
		, TArray<int32>& OutPrimitiveIndexPerPoint) const
	{
		const bool bHasTolerance = ChordTolerance > 0.;
		UE_CLOGF(!bHasTolerance, LogNavDrivablePath, Warning
			, "FArcPath::Tessellate needs a positive chord tolerance, got %f; returning the primitive end points", ChordTolerance);
		OutPoints.Reset();
		OutPrimitiveIndexPerPoint.Reset();
		OutPoints.Add(Start.Location);
		OutPrimitiveIndexPerPoint.Add(0);

		FDirectedLocation2D State = Start;
		for (int32 PrimitiveIndex = 0; PrimitiveIndex < Primitives.Num(); ++PrimitiveIndex)
		{
			const FPrimitive& Primitive = Primitives[PrimitiveIndex];
			const bool bIsArc = Primitive.Type != EArcPathPrimitive::Straight && Primitive.Radius > 0.;
			int32 NumSteps = 1;
			if (bHasTolerance && bIsArc)
			{
				const double MaxStepLength = ChordLengthForSagitta(ChordTolerance, Primitive.Radius);
				NumSteps = MaxStepLength > 0. ? FMath::Max(1, FMath::CeilToInt32(Primitive.Length / MaxStepLength)) : 1;
			}

			// A chord the caller rejects splits down to the sagitta floor; a straight never splits, since its chord is the primitive.
			const double MinChordLength = bIsArc ? ChordLengthForSagitta(FMath::Max(MinChordTolerance, UE_DOUBLE_SMALL_NUMBER), Primitive.Radius)
				: Primitive.Length;
			for (int32 Step = 1; Step <= NumSteps; ++Step)
			{
				const double FromLength = Primitive.Length * (Step - 1) / NumSteps;
				const double ToLength = Primitive.Length * Step / NumSteps;
				AppendChords(State, Primitive, PrimitiveIndex, FromLength, ToLength, MinChordLength, AcceptsChord, 0, OutPoints
					, OutPrimitiveIndexPerPoint);
			}

			State = Advance(State, Primitive);
		}
	}

	void FArcPath::Append(const FArcPath& Next)
	{
		if (Primitives.IsEmpty())
		{
			Start = Next.Start;
		}

		for (const FPrimitive& Primitive : Next.Primitives)
		{
			if (Primitive.Length <= 0.)
			{
				continue;
			}

			if (Primitives.Num() > 0)
			{
				FPrimitive& Last = Primitives.Last();
				if (Last.Type == Primitive.Type && FMath::IsNearlyEqual(Last.Radius, Primitive.Radius))
				{
					Last.Length += Primitive.Length;
					continue;
				}
			}

			Primitives.Add(Primitive);
		}
	}
}
