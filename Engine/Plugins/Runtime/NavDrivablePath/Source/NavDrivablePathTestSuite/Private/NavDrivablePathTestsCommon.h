// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AI/Navigation/NavigationTypes.h"
#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "CoreTypes.h"
#include "Math/Box2D.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathDubins.h"
#include "NavDrivablePathFreeSpace.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathTypes.h"
#include "Templates/Tuple.h"

namespace UE::NavDrivablePath::Test
{
	/** Linear congruential generator with the Numerical Recipes constants; the sequence depends on the seed alone. */
	struct FDeterministicRandom
	{
		static constexpr uint32 Multiplier = 1664525u;
		static constexpr uint32 Increment = 1013904223u;
		/** 2^32, so Next returns at least 0 and under 1. */
		static constexpr double Modulus = 4294967296.;

		uint32 State;

		explicit FDeterministicRandom(const uint32 Seed)
			: State(Seed)
		{
		}

		double Next()
		{
			State = State * Multiplier + Increment;
			return static_cast<double>(State) / Modulus;
		}

		/** A point drawn X then Y in two statements, since a call's argument evaluation order is unspecified. */
		FVector2D NextPoint(const FVector2D& Min, const FVector2D& Max)
		{
			const double X = FMath::Lerp(Min.X, Max.X, Next());
			const double Y = FMath::Lerp(Min.Y, Max.Y, Next());
			return FVector2D(X, Y);
		}

		/** NextPoint, then a heading drawn over the full turn. */
		FDirectedLocation2D NextDirectedLocation(const FVector2D& Min, const FVector2D& Max)
		{
			const FVector2D Location = NextPoint(Min, Max);
			return FDirectedLocation2D(Location, Next() * UE_DOUBLE_TWO_PI);
		}
	};

	/** Keeps the planner's slow-plan warning from firing for an hour; the tests report their own times. */
	constexpr float NoPlanTimeWarningSeconds = 3600.f;

	constexpr double MillisecondsPerSecond = 1000.;
	constexpr double MicrosecondsPerMillisecond = 1000.;
	constexpr double PercentPerUnit = 100.;

	/** Returns the value Fraction of the way through the sorted values, rank rounded down, or 0 for none; sorts InOutValues in place. */
	inline double Percentile(TArray<double>& InOutValues, const double Fraction)
	{
		if (InOutValues.IsEmpty())
		{
			return 0.;
		}

		Algo::Sort(InOutValues);
		return InOutValues[FMath::Clamp(FMath::FloorToInt32(Fraction * (InOutValues.Num() - 1)), 0, InOutValues.Num() - 1)];
	}

	/** Spread of the headings DrawHeadingAlongLeg draws: 30 degrees either side of the leg. */
	constexpr double HeadingSpreadInRadians = UE_DOUBLE_PI / 3.;

	/** Draws a heading within half of HeadingSpreadInRadians either side of Leg's direction, in one draw. */
	inline double DrawHeadingAlongLeg(const FVector2D& Leg, FDeterministicRandom& InOutRandom)
	{
		return FMath::Atan2(Leg.Y, Leg.X) + (InOutRandom.Next() - 0.5) * HeadingSpreadInRadians;
	}

	inline FArcPath MakeSinglePrimitivePath(const FDirectedLocation2D& Start, const EArcPathPrimitive Type, const double Length, const double Radius)
	{
		FArcPath Path;
		Path.Start = Start;
		FArcPath::FPrimitive& Primitive = Path.Primitives.AddDefaulted_GetRef();
		Primitive.Type = Type;
		Primitive.Length = Length;
		Primitive.Radius = Radius;
		return Path;
	}

	inline FArcPath MakeStraightPath(const FVector2D& From, const FVector2D& To)
	{
		const FVector2D Delta = To - From;
		return MakeSinglePrimitivePath(FDirectedLocation2D(From, FMath::Atan2(Delta.Y, Delta.X)), EArcPathPrimitive::Straight, Delta.Size(), 0.);
	}

	/** Writes every word that exists for the pair as a path, shortest first, and returns how many were written. */
	int32 SolveAllWords(const FDirectedLocation2D& From
		, const FDirectedLocation2D& To
		, const double Radius
		, TArray<FArcPath, TInlineAllocator<Dubins::MaxWords>>& OutWords);

	/** Shortest word, ignoring obstacles; OutPath is untouched when none exists. */
	bool TrySolveShortestPath(const FDirectedLocation2D& From, const FDirectedLocation2D& To, const double Radius, FArcPath& OutPath);

	/**
	 * True when the arc meets the segment A-B; the arc's ends count, and so do the segment's within Planar::DoSegmentsIntersect's end slack.
	 * A segment shorter than the square root of UE_DOUBLE_SMALL_NUMBER meets nothing.
	 */
	bool DoesArcIntersectSegment(const FArc& Arc, const FVector2D& A, const FVector2D& B);

	/**
	 * True when the union of the intervals covers 0 to 1; a gap under Planar::CoverageEpsilon is rounding. Sorts the intervals by start.
	 * This is the definition FPolygonFreeSpace::IsArcPathInside computes lazily.
	 */
	bool DoIntervalsCoverUnitInterval(Planar::FParameterIntervals& InOutIntervals);

	/** Adds an axis-aligned rectangle at height Z, counterclockwise from (X0, Y0), and returns its polygon index. */
	inline int32 AddRectangle(FPolygonFreeSpace& InOutFreeSpace
		, const double X0
		, const double Y0
		, const double X1
		, const double Y1
		, const double Z = 0.)
	{
		const FVector Vertices[4] = { FVector(X0, Y0, Z), FVector(X1, Y0, Z), FVector(X1, Y1, Z), FVector(X0, Y1, Z) };
		return InOutFreeSpace.AddPoly(Vertices);
	}

	/** Turning radius of the hand-built cases, in centimeters. */
	constexpr float HandBuiltTurnRadiusInCm = 400.f;

	/** Solve budget of one lattice attempt on a hand-built case; the bend plans well within it. */
	constexpr int32 HandBuiltMaxSolves = 8000;

	/** Width of the hand-built bend's two legs, wide enough for the lattice to plan the bend. */
	constexpr double HandBuiltBendWidthInCm = 1500.;

	/** Width of the hand-built street, too narrow for a U-turn at HandBuiltTurnRadiusInCm. */
	constexpr double HandBuiltStreetWidthInCm = 300.;

	/** Holds a free space built by hand in centimeters, with the route and end states a test plans between. */
	struct FHandBuiltCase
	{
		explicit FHandBuiltCase(const FNavDrivablePathPlanParams& Params)
			: FreeSpace(Params.GetFreeSpaceBucketSize(), Params.ContainmentTolerance)
		{
		}

		FPolygonFreeSpace FreeSpace;
		TArray<FVector2D> Route;
		FDirectedLocation2D Start;
		FDirectedLocation2D Goal;
	};

	/** Params at HandBuiltTurnRadiusInCm that plan on the polygons' lattice alone: no corner arcs, no band and no plan-time warning. */
	inline FNavDrivablePathPlanParams MakeHandBuiltParams()
	{
		FNavDrivablePathPlanParams Params;
		Params.MinTurnRadius = HandBuiltTurnRadiusInCm;
		Params.MaxSolves = HandBuiltMaxSolves;
		Params.bBandFirstAttempt = false;
		Params.bCornerArcFirstAttempt = false;
		Params.PlanTimeWarningSeconds = NoPlanTimeWarningSeconds;
		return Params;
	}

	/** An L bend: 30 m along X, then 60 m along Y, from facing X near its start to facing Y near its far end. */
	inline void MakeHandBuiltBend(FHandBuiltCase& OutCase)
	{
		constexpr double LegLength = 3000.;
		constexpr double Middle = 0.5 * HandBuiltBendWidthInCm;
		const FVector Leg[4] = { FVector(0., 0., 0.), FVector(LegLength, 0., 0.), FVector(LegLength, HandBuiltBendWidthInCm, 0.), FVector(0., HandBuiltBendWidthInCm, 0.) };
		const FVector Turn[4] = { FVector(LegLength, 0., 0.), FVector(LegLength + HandBuiltBendWidthInCm, 0., 0.), FVector(LegLength + HandBuiltBendWidthInCm, 2. * LegLength, 0.)
			, FVector(LegLength, 2. * LegLength, 0.) };
		OutCase.FreeSpace.AddPoly(Leg);
		OutCase.FreeSpace.AddPoly(Turn);
		OutCase.Route = { FVector2D(300., Middle), FVector2D(LegLength + Middle, Middle), FVector2D(LegLength + Middle, 5500.) };
		OutCase.Start = FDirectedLocation2D(OutCase.Route[0], 0.);
		OutCase.Goal = FDirectedLocation2D(OutCase.Route.Last(), UE_DOUBLE_HALF_PI);
	}

	/** A straight street HandBuiltStreetWidthInCm wide whose goal faces back the way the start came, a U-turn no word fits, so every search ends blocked or out of solves. */
	inline void MakeHandBuiltNarrowUTurn(FHandBuiltCase& OutCase)
	{
		constexpr double Length = 3000.;
		constexpr double Middle = 0.5 * HandBuiltStreetWidthInCm;
		const FVector Street[4] = { FVector(0., 0., 0.), FVector(Length, 0., 0.), FVector(Length, HandBuiltStreetWidthInCm, 0.), FVector(0., HandBuiltStreetWidthInCm, 0.) };
		OutCase.FreeSpace.AddPoly(Street);
		OutCase.Route = { FVector2D(300., Middle), FVector2D(Length - 300., Middle) };
		OutCase.Start = FDirectedLocation2D(OutCase.Route[0], 0.);
		OutCase.Goal = FDirectedLocation2D(OutCase.Route.Last(), UE_DOUBLE_PI);
	}

	/** Twice the signed area of the triangle A, B, C; positive when C is counterclockwise of B around A. */
	inline double TriangleDoubleArea(const FVector2D& A, const FVector2D& B, const FVector2D& C)
	{
		return FVector2D::CrossProduct(B - A, C - A);
	}

	/**
	 * The portal between two polygons given as vertex lists, as ARecastNavMesh::GetPolyNeighbors reports it: the segment where
	 * their XY boxes touch. Boxes that overlap in area give a span across the overlap, which only a polygon the free space drops has.
	 */
	FNavigationPortalEdge MakePortalEdgeBetweenPolys(const TConstArrayView<FVector> FromPoly
		, const TConstArrayView<FVector> ToPoly
		, const NavNodeRef ToRef);

	/** A free space built through BuildAlongRoute from hand-written polygons and their adjacency. */
	struct FHandBuiltMesh
	{
		TArray<TArray<FVector>> Polys;
		TArray<TPair<int32, int32>> Links;

		int32 AddRectangle(const double X0, const double Y0, const double X1, const double Y1, const double Z)
		{
			Polys.Add({ FVector(X0, Y0, Z), FVector(X1, Y0, Z), FVector(X1, Y1, Z), FVector(X0, Y1, Z) });
			return Polys.Num() - 1;
		}

		bool TryBuild(const TConstArrayView<int32> Seeds
			, const TConstArrayView<FVector2D> Route
			, const double RangeInCells
			, FPolygonFreeSpace& OutFreeSpace) const;
	};
}
