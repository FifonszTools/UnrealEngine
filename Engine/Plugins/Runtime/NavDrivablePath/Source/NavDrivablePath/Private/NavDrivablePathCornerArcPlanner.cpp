// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavDrivablePathCornerArcPlanner.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "NavDrivablePathDubins.h"
#include "NavDrivablePathFreeSpace.h"
#include "NavDrivablePathModule.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathStationLattice.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace UE::NavDrivablePath
{
	namespace
	{
		/**
		 * A route vertex turning by less than this (2 degrees) is not a corner and gets no turning circle. String pulling through fragments
		 * touches straight walls by about this much, and two such touches turning opposite ways leave no tangent between their circles.
		 */
		constexpr double MinCornerTurnInRadians = 0.035;

		/**
		 * How far inside its turning circle the vertex it turns around sits, as a fraction of the target radius. Two circles of
		 * opposite turns at consecutive vertices overlap by twice this, so a larger margin fails more S-bends.
		 */
		constexpr double VertexMarginInRadii = 0.01;

		/** A corner blamed for a primitive outside the free space shrinks its radius by this each round. */
		constexpr double CornerRadiusShrinkFactor = 0.75;

		/** Repair rounds before BuildBestChain gives up; the radius floor ends most failures earlier. */
		constexpr int32 MaxShrinkRounds = 12;

		/**
		 * A corner arc sweeping more than the route's turn plus this has looped around its circle instead of turning at the corner; a
		 * short S-bend needs sweeps well past its turns, a loop adds a whole turn.
		 */
		constexpr double CornerLoopSlackInRadians = UE_DOUBLE_PI;

		/** A primitive shorter than this joins two coincident points and is not added. */
		constexpr double DegenerateLength = 1e-9;

		/** Circles a chain holds without allocating: the two end circles and a corner count most routes stay under. */
		constexpr int32 InlineCircles = 16;

		/** Corners one repair round shrinks or drops without allocating. */
		constexpr int32 InlineRepairedCorners = 8;

		double HeadingOf(const FVector2D& Direction)
		{
			return FMath::Atan2(Direction.Y, Direction.X);
		}

		EArcPathPrimitive TurnTypeOfSign(const double Sign)
		{
			return Sign > 0. ? EArcPathPrimitive::TurnRight : EArcPathPrimitive::TurnLeft;
		}

		/** Holds a circle driven around in one direction: Sign is +1 when the heading increases along it, a right turn in world space. */
		struct FTurningCircle
		{
			FVector2D Center = FVector2D::ZeroVector;
			double Radius = 0.;
			double Sign = 1.;

			/** Returns the circle of radius InRadius that State drives onto when it turns toward InSign. */
			static FTurningCircle FromState(const FDirectedLocation2D& State, const double InRadius, const double InSign)
			{
				return FTurningCircle{ FArcPath::GetArcCenter(State, TurnTypeOfSign(InSign), InRadius), InRadius, InSign };
			}

			/** Returns the state on the circle whose heading is HeadingInRadians: the inverse of FArcPath::GetArcCenter. */
			FDirectedLocation2D GetStateAtHeading(const double HeadingInRadians) const
			{
				const FVector2D Direction(FMath::Cos(HeadingInRadians), FMath::Sin(HeadingInRadians));
				return FDirectedLocation2D(Center + Sign * Radius * Planar::LeftOf(Direction), HeadingInRadians, Direction);
			}
		};

		/**
		 * Finds the straight that leaves From along its turn and enters To along its turn: the external tangent for circles
		 * turning the same way, the internal one otherwise. False when the circles are too close for it.
		 */
		bool FindCommonTangent(const FTurningCircle& From, const FTurningCircle& To, FVector2D& OutDirection, double& OutLength)
		{
			const FVector2D Delta = To.Center - From.Center;
			const double Distance = Delta.Size();
			// A point on a circle with tangent direction T lies at Sign * Radius * LeftOf(T) from the center, so the two tangent
			// points differ by Delta + SignedRadiusDifference * LeftOf(T), which must run along T.
			const double SignedRadiusDifference = To.Sign * To.Radius - From.Sign * From.Radius;
			const double LengthSquared = Distance * Distance - SignedRadiusDifference * SignedRadiusDifference;
			if (Distance <= DegenerateLength || LengthSquared < 0.)
			{
				return false;
			}

			OutLength = FMath::Sqrt(LengthSquared);
			const FVector2D Along = Delta / Distance;
			OutDirection = (OutLength / Distance) * Along + (SignedRadiusDifference / Distance) * Planar::LeftOf(Along);
			return true;
		}

		/** Holds a route vertex the path turns around, with the turning circle's current radius. */
		struct FCorner
		{
			/** Index of the vertex in the route CollectCorners read. */
			int32 RouteVertex = INDEX_NONE;
			FVector2D Vertex = FVector2D::ZeroVector;
			/** Unit bisector pointing into the turn, where the turning circle's center lies. */
			FVector2D InwardBisector = FVector2D::ZeroVector;
			double Sign = 1.;
			double TurnAngle = 0.;
			double Radius = 0.;

			FTurningCircle MakeCircle(const double VertexMargin) const
			{
				return FTurningCircle{ Vertex + (Radius - VertexMargin) * InwardBisector, Radius, Sign };
			}
		};

		/** Collects the corners of the route in route order, each at Radius; collinear vertices and degenerate legs make none. */
		void CollectCorners(const TConstArrayView<FVector2D> Route, const double Radius, TArray<FCorner>& OutCorners)
		{
			OutCorners.Reset();
			const FRouteGeometry Geometry(Route);
			for (int32 Vertex = 1; Vertex + 1 < Route.Num(); ++Vertex)
			{
				// GetSignedTurn is zero at a degenerate leg, which the turn threshold then skips with the collinear vertices.
				const double Turn = Geometry.GetSignedTurn(Vertex);
				if (FMath::Abs(Turn) < MinCornerTurnInRadians)
				{
					continue;
				}

				const FVector2D& Incoming = Geometry.Directions[Vertex - 1];
				const FVector2D& Outgoing = Geometry.Directions[Vertex];

				FCorner& Corner = OutCorners.AddDefaulted_GetRef();
				Corner.RouteVertex = Vertex;
				Corner.Vertex = Route[Vertex];
				Corner.InwardBisector = (Outgoing - Incoming).GetSafeNormal();
				Corner.Sign = Turn > 0. ? 1. : -1.;
				Corner.TurnAngle = FMath::Abs(Turn);
				Corner.Radius = Radius;
			}
		}

		/** Names the corners a primitive of a chain is blamed on when it fails: the corner it turns at, or the two a join runs between. */
		struct FPrimitiveBlame
		{
			int32 FirstCorner = INDEX_NONE;
			int32 SecondCorner = INDEX_NONE;
		};

		/**
		 * Returns the blame of an end circle that swept Sweep past the word turn limits. The short way round, at most a half turn, its sweep
		 * follows the tangent to its corner's circle, which a smaller circle tilts less, so CornerBlame shrinks that corner. No shrink helps the
		 * long way round, which the other sign avoids, so it blames no corner.
		 */
		FPrimitiveBlame EndCircleBlame(const double Sweep, const FPrimitiveBlame& CornerBlame)
		{
			return Sweep <= UE_DOUBLE_PI ? CornerBlame : FPrimitiveBlame();
		}

		/** Holds a chain under construction: the path and one blame per primitive, kept in step by Append. */
		struct FBlamedChain
		{
			FArcPath Path;
			TArray<FPrimitiveBlame> Blame;

			void Reset(const FDirectedLocation2D& Start)
			{
				Path = FArcPath();
				Path.Start = Start;
				Blame.Reset();
			}

			/** Drops a primitive of at most DegenerateLength and merges a same-type same-radius one into the last, as FArcPath::Append merges. */
			void Append(const FArcPath::FPrimitive& Primitive, const FPrimitiveBlame& PrimitiveBlame)
			{
				if (Primitive.Length <= DegenerateLength)
				{
					return;
				}

				if (!Path.Primitives.IsEmpty())
				{
					FArcPath::FPrimitive& Last = Path.Primitives.Last();
					if (Last.Type == Primitive.Type && FMath::IsNearlyEqual(Last.Radius, Primitive.Radius))
					{
						Last.Length += Primitive.Length;
						return;
					}
				}

				Path.Primitives.Add(Primitive);
				Blame.Add(PrimitiveBlame);
			}

			void AppendArc(const double Sign, const double Radius, const double SweepAngle, const FPrimitiveBlame& PrimitiveBlame)
			{
				Append(FArcPath::FPrimitive{ TurnTypeOfSign(Sign), SweepAngle * Radius, Radius }, PrimitiveBlame);
			}

			void AppendStraight(const double Length, const FPrimitiveBlame& PrimitiveBlame)
			{
				Append(FArcPath::FPrimitive{ EArcPathPrimitive::Straight, Length, 0. }, PrimitiveBlame);
			}
		};

		/** Says why MakeChain returned no chain. */
		enum class EChainFailure : uint8
		{
			/**
			 * Two consecutive circles have no common tangent and no Dubins word inside the free space joins them, or the pair after
			 * them has no tangent either, so the word has no arrival state.
			 */
			NoJoin,
			/** A corner arc swept more than its turn plus CornerLoopSlackInRadians, or the start or goal circle more than the word turn limits allow one arc. */
			Loop,
		};

		/** Holds what every chain of one BuildBestChain call shares. */
		template <typename FreeSpaceType>
		struct TChainInput
		{
			const FreeSpaceType& FreeSpace;
			FDirectedLocation2D Start;
			FDirectedLocation2D Goal;
			double Radius = 0.;
			/** Bounds the Dubins joins, and the sweep of the start and goal circles, each one arc, by the lesser limit. */
			FWordTurnLimits TurnLimits;
		};

		/** Holds what one MakeChain call writes: the chain when it returns true, else why it failed and the corners to blame. */
		struct FChainResult
		{
			FBlamedChain Chain;
			FPrimitiveBlame FailedBlame;
			EChainFailure Failure = EChainFailure::NoJoin;
		};

		/**
		 * Finds the heading the chain leaves circle Index at: along its common tangent to circle Index + 1, with the tangent's length
		 * in OutStraightLength, or GoalHeading with length 0 on the last circle. False when the two circles have no common tangent.
		 */
		bool FindDepartureHeading(const TConstArrayView<FTurningCircle> Circles
			, const int32 Index
			, const double GoalHeading
			, double& OutHeading
			, double& OutStraightLength)
		{
			if (Index == Circles.Num() - 1)
			{
				OutHeading = GoalHeading;
				OutStraightLength = 0.;
				return true;
			}

			FVector2D Tangent;
			if (!FindCommonTangent(Circles[Index], Circles[Index + 1], Tangent, OutStraightLength))
			{
				return false;
			}

			OutHeading = HeadingOf(Tangent);
			return true;
		}

		/**
		 * Builds the chain start circle, corner circles, goal circle joined by common tangents from the start state; two circles with no
		 * common tangent are joined by the shortest Dubins word inside the free space at the smaller of their radii. InOutStats counts the
		 * searches and the joins. False when a pair cannot be joined or a corner arc loops; OutResult then says which and names the corners.
		 */
		template <typename FreeSpaceType>
		bool MakeChain(const TChainInput<FreeSpaceType>& Input
			, const TConstArrayView<FCorner> Corners
			, const double StartSign
			, const double GoalSign
			, FChainResult& OutResult
			, FCornerArcPlanner::FStats& InOutStats)
		{
			const double VertexMargin = VertexMarginInRadii * Input.Radius;
			const double MaxEndCircleSweep = FMath::Min(Input.TurnLimits.MaxNetTurn, Input.TurnLimits.MaxArcTurn);
			TArray<FTurningCircle, TInlineAllocator<InlineCircles>> Circles;
			Circles.Add(FTurningCircle::FromState(Input.Start, Input.Radius, StartSign));
			for (const FCorner& Corner : Corners)
			{
				Circles.Add(Corner.MakeCircle(VertexMargin));
			}

			Circles.Add(FTurningCircle::FromState(Input.Goal, Input.Radius, GoalSign));
			const int32 GoalCircle = Circles.Num() - 1;
			const double GoalHeading = Input.Goal.GetHeadingInRadians();

			// Circle Index + 1 is corner Index; the start and goal circles blame the corner next to them.
			const auto CornerOfCircle = [&Corners](const int32 CircleIndex)
			{
				return Corners.IsEmpty() ? INDEX_NONE : FMath::Clamp(CircleIndex - 1, 0, Corners.Num() - 1);
			};

			FBlamedChain& Chain = OutResult.Chain;
			Chain.Reset(Input.Start);
			FArcPath Word;
			double Heading = Input.Start.GetHeadingInRadians();
			for (int32 Index = 0; Index < GoalCircle; ++Index)
			{
				const FTurningCircle& Circle = Circles[Index];
				const FPrimitiveBlame ArcBlame{ CornerOfCircle(Index), INDEX_NONE };
				const FPrimitiveBlame JoinBlame{ CornerOfCircle(Index), CornerOfCircle(Index + 1) };
				double DepartureHeading = 0.;
				double StraightLength = 0.;
				if (FindDepartureHeading(Circles, Index, GoalHeading, DepartureHeading, StraightLength))
				{
					const double Sweep = Planar::WrapToTwoPi(Circle.Sign * (DepartureHeading - Heading));
					const bool bIsCorner = Index > 0;
					if (bIsCorner && Sweep > Corners[Index - 1].TurnAngle + CornerLoopSlackInRadians)
					{
						OutResult.FailedBlame = FPrimitiveBlame{ Index - 1, INDEX_NONE };
						OutResult.Failure = EChainFailure::Loop;
						return false;
					}

					// The start circle turned past the limits: the long way round, or the short way past a limit under a half turn.
					if (!bIsCorner && Sweep > MaxEndCircleSweep)
					{
						OutResult.FailedBlame = EndCircleBlame(Sweep, ArcBlame);
						OutResult.Failure = EChainFailure::Loop;
						return false;
					}

					Chain.AppendArc(Circle.Sign, Circle.Radius, Sweep, ArcBlame);
					Chain.AppendStraight(StraightLength, JoinBlame);
					Heading = DepartureHeading;
					continue;
				}

				// No tangent: a Dubins word joins where the chain arrives on this circle to where it leaves the next one.
				double NextDepartureHeading = 0.;
				double NextStraightLength = 0.;
				if (!FindDepartureHeading(Circles, Index + 1, GoalHeading, NextDepartureHeading, NextStraightLength))
				{
					// The next circle has no tangent to the one after it either, so the word has no arrival state; that pair is blamed.
					OutResult.FailedBlame = FPrimitiveBlame{ CornerOfCircle(Index + 1), CornerOfCircle(Index + 2) };
					OutResult.Failure = EChainFailure::NoJoin;
					return false;
				}

				++InOutStats.NumSolves;
				const FTurningCircle& Next = Circles[Index + 1];
				const double Radius = FMath::Min(Circle.Radius, Next.Radius);
				if (!Dubins::SolveShortestPathInside(Circle.GetStateAtHeading(Heading), Next.GetStateAtHeading(NextDepartureHeading), Radius
					, Input.FreeSpace, Word, Input.TurnLimits))
				{
					OutResult.FailedBlame = JoinBlame;
					OutResult.Failure = EChainFailure::NoJoin;
					return false;
				}

				for (const FArcPath::FPrimitive& Primitive : Word.Primitives)
				{
					Chain.Append(Primitive, JoinBlame);
				}

				++InOutStats.NumJoins;
				Heading = NextDepartureHeading;
			}

			const FTurningCircle& Goal = Circles[GoalCircle];
			const double GoalSweep = Planar::WrapToTwoPi(Goal.Sign * (GoalHeading - Heading));
			// The goal circle turned past the limits, as the start circle may.
			if (GoalSweep > MaxEndCircleSweep)
			{
				OutResult.FailedBlame = EndCircleBlame(GoalSweep, FPrimitiveBlame{ CornerOfCircle(GoalCircle), INDEX_NONE });
				OutResult.Failure = EChainFailure::Loop;
				return false;
			}

			Chain.AppendArc(Goal.Sign, Goal.Radius, GoalSweep, FPrimitiveBlame{ CornerOfCircle(GoalCircle), INDEX_NONE });
			return true;
		}

		/** Returns the index of the first primitive the free space does not contain, or INDEX_NONE when it contains the whole path. */
		template <typename FreeSpaceType>
		int32 FindFirstPrimitiveOutside(const FreeSpaceType& FreeSpace, const FArcPath& Path)
		{
			if (FreeSpace.IsArcPathInside(Path))
			{
				return INDEX_NONE;
			}

			FArcPath Single;
			Single.Start = Path.Start;
			Single.Primitives.SetNum(1);
			for (int32 Index = 0; Index < Path.Primitives.Num(); ++Index)
			{
				Single.Primitives[0] = Path.Primitives[Index];
				if (!FreeSpace.IsArcPathInside(Single))
				{
					return Index;
				}

				Single.Start = FArcPath::Advance(Single.Start, Single.Primitives[0]);
			}

			// The primitives pass one by one but the chain fails: rounding at a junction. Blame the first.
			return 0;
		}
	}

	FCornerArcPlanner::FCornerArcPlanner(const FPolygonFreeSpace& InFreeSpace, const FNavDrivablePathPlanParams& InParams)
		: FreeSpace(&InFreeSpace)
		, Params(InParams)
	{
	}

	FCornerArcPlanner::FCornerArcPlanner(const FOnDemandPolygonFreeSpace& InFreeSpace, const FNavDrivablePathPlanParams& InParams)
		: OnDemandFreeSpace(&InFreeSpace)
		, Params(InParams)
	{
	}

	bool FCornerArcPlanner::Plan(const TConstArrayView<FVector2D> Route
		, const FDirectedLocation2D& Start
		, const FDirectedLocation2D& Goal
		, FArcPath& OutPath)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::CornerArcPlan);
		Stats = FStats();
		return OnDemandFreeSpace != nullptr
			? PlanOn(*OnDemandFreeSpace, Route, Start, Goal, OutPath)
			: PlanOn(*FreeSpace, Route, Start, Goal, OutPath);
	}

	template <typename FreeSpaceType>
	bool FCornerArcPlanner::PlanOn(const FreeSpaceType& InFreeSpace
		, const TConstArrayView<FVector2D> Route
		, const FDirectedLocation2D& Start
		, const FDirectedLocation2D& Goal
		, FArcPath& OutPath)
	{
		const double Radius = Params.MinTurnRadius;
		if (Radius <= 0.)
		{
			UE_LOGF(LogNavDrivablePath, Warning, "Corner arc plan rejected MinTurnRadius %f, which must be positive.", Radius);
			return false;
		}

		if (!BuildBestChain(InFreeSpace, Route, Start, Goal, Radius, OutPath))
		{
			return false;
		}

		// The lattice re-solves a word once at the slope-corrected radius and rejects a second growth; the chains do the same.
		constexpr double RadiusGrowth = 1. + NegligibleRadiusGrowth;
		const double SlopeRadius = InFreeSpace.GetSlopeCorrectedRadius(OutPath, Radius);
		if (SlopeRadius <= Radius * RadiusGrowth)
		{
			return true;
		}

		// An on-demand free space whose neighbor query failed cannot answer the slope, and no chain is built at its answer.
		if (SlopeRadius == UnknownSlopeRadius)
		{
			return false;
		}

		return BuildBestChain(InFreeSpace, Route, Start, Goal, SlopeRadius, OutPath)
			&& InFreeSpace.GetSlopeCorrectedRadius(OutPath, Radius) <= SlopeRadius * RadiusGrowth;
	}

	template <typename FreeSpaceType>
	bool FCornerArcPlanner::BuildBestChain(const FreeSpaceType& InFreeSpace
		, const TConstArrayView<FVector2D> InRoute
		, const FDirectedLocation2D& Start
		, const FDirectedLocation2D& Goal
		, const double Radius
		, FArcPath& OutPath)
	{
		TArray<FVector2D> Route(InRoute.GetData(), InRoute.Num());
		TArray<FCorner> Corners;
		CollectCorners(Route, Radius, Corners);
		Stats.NumCorners = Corners.Num();
		const double MinCornerRadius = Params.GetCornerArcMinRadiusFraction() * Radius;
		const TChainInput<FreeSpaceType> Input{ InFreeSpace, Start, Goal, Radius, Params.GetWordTurnLimits() };
		constexpr double Signs[2] = { 1., -1. };
		FChainResult Candidates[UE_ARRAY_COUNT(Signs) * UE_ARRAY_COUNT(Signs)];
		double Lengths[UE_ARRAY_COUNT(Candidates)] = {};
		TArray<int32, TInlineAllocator<UE_ARRAY_COUNT(Candidates)>> Built;
		TArray<int32, TInlineAllocator<InlineRepairedCorners>> CornersToShrink;
		TArray<int32, TInlineAllocator<InlineRepairedCorners>> CornersToDrop;
		for (int32 Round = 0; Round < MaxShrinkRounds; ++Round)
		{
			++Stats.NumRounds;
			CornersToShrink.Reset();
			CornersToDrop.Reset();
			Built.Reset();
			int32 NumTried = 0;
			for (const double StartSign : Signs)
			{
				for (const double GoalSign : Signs)
				{
					const int32 CandidateIndex = NumTried++;
					FChainResult& Candidate = Candidates[CandidateIndex];
					if (!MakeChain(Input, Corners, StartSign, GoalSign, Candidate, Stats))
					{
						++(Candidate.Failure == EChainFailure::Loop ? Stats.NumLoopFailures : Stats.NumJoinFailures);
						// Of two corners that cannot be joined, the smaller turn goes; a lone corner, or one next to an end circle, shrinks.
						const FPrimitiveBlame& Failed = Candidate.FailedBlame;
						const bool bTwoCorners = Failed.FirstCorner != INDEX_NONE && Failed.SecondCorner != INDEX_NONE
							&& Failed.FirstCorner != Failed.SecondCorner;
						if (bTwoCorners)
						{
							const bool bFirstSmaller = Corners[Failed.FirstCorner].TurnAngle < Corners[Failed.SecondCorner].TurnAngle;
							CornersToDrop.AddUnique(bFirstSmaller ? Failed.FirstCorner : Failed.SecondCorner);
						}
						else
						{
							CornersToShrink.AddUnique(Failed.FirstCorner);
							CornersToShrink.AddUnique(Failed.SecondCorner);
						}

						continue;
					}

					Lengths[CandidateIndex] = Candidate.Chain.Path.GetLength();
					Built.Add(CandidateIndex);
				}
			}

			// The round returns the shortest chain inside the free space, so the chains are tested shortest first and the first inside ends
			// it, the others untested; the stable sort keeps the sign order between equal lengths. A round without one tests every chain.
			Built.StableSort([&Lengths](const int32 A, const int32 B)
			{
				return Lengths[A] < Lengths[B];
			});
			for (const int32 CandidateIndex : Built)
			{
				const FBlamedChain& Chain = Candidates[CandidateIndex].Chain;
				const int32 Outside = FindFirstPrimitiveOutside(InFreeSpace, Chain.Path);
				if (Outside == INDEX_NONE)
				{
					OutPath = Chain.Path;
					return true;
				}

				++Stats.NumContainmentFailures;
				// A free space that fails every query rejects a chain with no primitive too, which has no corner to blame.
				if (Chain.Blame.IsValidIndex(Outside))
				{
					CornersToShrink.AddUnique(Chain.Blame[Outside].FirstCorner);
					CornersToShrink.AddUnique(Chain.Blame[Outside].SecondCorner);
				}
			}

			if (!CornersToDrop.IsEmpty())
			{
				// Removes the dropped vertices from the route and collects the corners again. A survivor keeps its radius, found by its vertex:
				// a neighbor whose turn falls under the threshold once the vertex is gone leaves the list, so indices no longer pair up.
				CornersToDrop.Sort();
				TArray<FCorner> Kept = Corners;
				for (int32 Index = CornersToDrop.Num() - 1; Index >= 0; --Index)
				{
					const int32 DroppedVertex = Corners[CornersToDrop[Index]].RouteVertex;
					Route.RemoveAt(DroppedVertex);
					Kept.RemoveAt(CornersToDrop[Index]);
					for (FCorner& Corner : Kept)
					{
						Corner.RouteVertex -= Corner.RouteVertex > DroppedVertex ? 1 : 0;
					}
				}

				Stats.NumCornersDropped += CornersToDrop.Num();
				CollectCorners(Route, Radius, Corners);
				for (FCorner& Corner : Corners)
				{
					const int32 Vertex = Corner.RouteVertex;
					const FCorner* const Survivor = Kept.FindByPredicate([Vertex](const FCorner& KeptCorner)
					{
						return KeptCorner.RouteVertex == Vertex;
					});
					if (Survivor != nullptr)
					{
						Corner.Radius = Survivor->Radius;
					}
				}

				continue;
			}

			CornersToShrink.Remove(INDEX_NONE);
			if (CornersToShrink.IsEmpty())
			{
				return false;
			}

			// A corner at the floor has no smaller circle to try and keeps its radius; one whose shrink would pass the floor tries the floor
			// itself. The blame pools the four start and goal sign combinations, so the run ends only when no blamed corner can shrink.
			bool bShrankACorner = false;
			for (const int32 CornerIndex : CornersToShrink)
			{
				double& CornerRadius = Corners[CornerIndex].Radius;
				if (CornerRadius > MinCornerRadius)
				{
					CornerRadius = FMath::Max(CornerRadius * CornerRadiusShrinkFactor, MinCornerRadius);
					bShrankACorner = true;
				}
			}

			if (!bShrankACorner)
			{
				++Stats.NumRadiusFloorFailures;
				return false;
			}
		}

		return false;
	}
}
