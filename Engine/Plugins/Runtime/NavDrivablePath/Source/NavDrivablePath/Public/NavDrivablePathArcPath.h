// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "CoreTypes.h"
#include "Math/Box2D.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathTypes.h"
#include "Templates/Function.h"

#define UE_API NAVDRIVABLEPATH_API

namespace UE::NavDrivablePath
{
	/** In world space (Z up) a turn that increases the heading angle atan2(Y, X) is a right turn. */
	enum class EArcPathPrimitive : uint8
	{
		TurnLeft,
		TurnRight,
		Straight,
	};

	/** Chains arcs and straight segments driven from a planar start state; the result type of every planner. */
	struct FArcPath
	{
		struct FPrimitive
		{
			EArcPathPrimitive Type = EArcPathPrimitive::Straight;
			double Length = 0.;
			/** Turning radius of an arc, which must be positive; zero for a straight. */
			double Radius = 0.;
		};

		/**
		 * The planar shape one primitive traces from a state: its ends, its box and, for an arc, its circle. A turn without a positive
		 * radius traces a straight, as Advance drives it. Costs one sine and cosine for an arc's end and none for a straight.
		 */
		struct FPrimitiveGeometry
		{
			UE_API FPrimitiveGeometry(const FDirectedLocation2D& State, const FPrimitive& Primitive);

			/** Returns the point at Parameter, from 0 at the start to 1 at the end. */
			FVector2D GetPointAtParameter(const double Parameter) const
			{
				return bIsStraight ? FMath::Lerp(Start, End.Location, Parameter) : Arc.GetPointAtAngle(Arc.StartAngle + Arc.SweepAngle * Parameter);
			}

			bool bIsStraight = true;
			FVector2D Start = FVector2D::ZeroVector;
			/** Holds the state after the primitive, which is the next primitive's start. */
			FDirectedLocation2D End;
			/** Holds the arc traced from Start, with its ends; a straight leaves it default-constructed. */
			FArc Arc;
			FBox2D Bounds = FBox2D(ForceInit);
		};

		FDirectedLocation2D Start;
		/** A Dubins word is three primitives, so a solve result never allocates. */
		TArray<FPrimitive, TInlineAllocator<4>> Primitives;

		UE_API double GetLength() const;
		UE_API FDirectedLocation2D GetEnd() const;

		/** State after driving Distance along the path; clamped between 0 and GetLength(). */
		UE_API FDirectedLocation2D GetDirectedLocationAtDistance(double Distance) const;

		/** State after driving Length along one primitive from State. */
		static UE_API FDirectedLocation2D Advance(const FDirectedLocation2D& State, const FPrimitive& Primitive, double Length);

		static FDirectedLocation2D Advance(const FDirectedLocation2D& State, const FPrimitive& Primitive)
		{
			return Advance(State, Primitive, Primitive.Length);
		}

		/** Center of the turning circle of an arc primitive that starts at State. */
		static UE_API FVector2D GetArcCenter(const FDirectedLocation2D& State, EArcPathPrimitive Type, double Radius);

		UE_API FBox2D GetBounds() const;

		/**
		 * Largest |signed heading change| from Start reached anywhere along the path, in radians. Opposite arcs cancel only once driven, so a
		 * figure-eight split across several words shows its full excursion here, which no single word's net turn does.
		 */
		UE_API double GetLargestHeadingExcursion() const;

		/** The highest less the lowest heading change from Start along the path, Start's own 0 included, in radians: a full circle spans 2 pi wherever it sits. */
		UE_API double GetHeadingSpan() const;

		/**
		 * How far GetLargestHeadingExcursion() goes past the least turn from Start's heading to GoalHeadingInRadians (at most pi), in radians.
		 * A path that turns only as much as its ends need returns 0 or less; a loop returns about 2 pi.
		 * It measures heading alone, not self-intersection: only a GetHeadingSpan() of at most pi rules a crossing out, and a path that crosses
		 * its own track can return little, such as 40 degrees for a 200 degree turn between two long straights.
		 */
		UE_API double GetExtraTurn(double GoalHeadingInRadians) const;

		/** The path's heading measured against the corners of the route it follows (GetTurnAlongRoute); all in radians. */
		struct FTurnAlongRoute
		{
			/** Largest |heading change from Start, less the route's own turning up to where the path is|. */
			double LargestExcursion = 0.;
			/**
			 * The larger of two spans, Start's own 0 included in each: the highest less the lowest of those heading changes, and the path's
			 * own GetHeadingSpan() less what the route's turning spans past three quarters of a turn. A circle the route does not make spans
			 * 2 pi by the first; one that straddles a corner, measured partly against each leg, by the second.
			 */
			double HeadingSpan = 0.;
			/** The least turn the goal heading needs past the route's turning where the path ends, at most pi. */
			double LeastTurn = 0.;

			/** How far LargestExcursion goes past LeastTurn: 0 or less when the path turns only as much as the route and its ends need. */
			double GetExtraTurn() const
			{
				return LargestExcursion - LeastTurn;
			}

			/** True when the chain loop check fails the path (FNavDrivablePathPlanParams::IsLoopChain on these measures). */
			bool IsLoop(const FNavDrivablePathPlanParams& Params) const
			{
				return Params.IsLoopChain(GetExtraTurn(), HeadingSpan);
			}
		};

		/**
		 * Measures the heading as GetLargestHeadingExcursion(), GetHeadingSpan() and GetExtraTurn() do, less the turning of Route's corners
		 * the path has passed, so a path round a block whose route turns 360 degrees turns about none extra. The path is sampled at a
		 * quarter of its least arc radius, about MaxRouteSamples points at most, and each sample takes the turning of the route segment
		 * nearest it, moving forward along the route only; a corner that reverses the route turns to the side the path has. Where the route
		 * retraces itself, segments it reverses between are equally near, and the sample takes the one whose turning is closest to its
		 * heading. Near a corner the path turns before the route does, which shows as a transient of up to about half the corner's turn.
		 * A route of fewer than three points has no corners and gives exactly those three measures.
		 */
		UE_API FTurnAlongRoute GetTurnAlongRoute(TConstArrayView<FVector2D> Route, double GoalHeadingInRadians) const;

		/** About the most points GetTurnAlongRoute samples on one path, which spaces them farther apart to keep near it; each primitive adds one. */
		static constexpr int32 MaxRouteSamples = 4096;

		/**
		 * Returns the polyline whose chord error stays under ChordTolerance; a tolerance that is not positive logs a warning and returns
		 * the primitive end points. OutPrimitiveIndexPerPoint holds, per point, the index of the primitive the point ends; the first
		 * point maps to primitive 0.
		 */
		UE_API void Tessellate(double ChordTolerance, TArray<FVector2D>& OutPoints, TArray<int32>& OutPrimitiveIndexPerPoint) const;

		/**
		 * Tessellates as above, then splits a chord of an arc that AcceptsChord rejects in two, again and again, until the predicate accepts
		 * it or its sagitta is under MinChordTolerance, which has to be positive; a straight is one chord whatever the predicate says.
		 */
		UE_API void Tessellate(double ChordTolerance
			, double MinChordTolerance
			, TFunctionRef<bool(const FVector2D& A, const FVector2D& B)> AcceptsChord
			, TArray<FVector2D>& OutPoints
			, TArray<int32>& OutPrimitiveIndexPerPoint) const;

		/**
		 * Appends Next, whose start must be this path's end; an empty path takes Next's start instead. A same-type
		 * same-radius primitive merges into the last one and zero-length primitives are dropped.
		 */
		UE_API void Append(const FArcPath& Next);
	};
}

#undef UE_API
