// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavDrivablePathStationLattice.h"
#include "Algo/Sort.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "NavDrivablePathModule.h"
#include "NavDrivablePathPlanarGeometry.h"

namespace UE::NavDrivablePath
{
	namespace
	{
		/** A leg shorter than this has no direction. */
		constexpr double DegenerateLegLength = UE_DOUBLE_SMALL_NUMBER;

		/** Most sites PlaceStationSites places on one route; a Spacing that would place more is refused with a warning. */
		constexpr int32 MaxStationSitesPerRoute = 100000;

		/** Station sites closer than this fraction of the spacing merge. */
		constexpr double MergeFraction = 0.25;

		/** The wall margin takes at most this fraction of the width from each side, so the inset cross-section keeps half the width. */
		constexpr double MaxMarginFraction = 0.25;

		/** A site this close to an end of the route is dropped: the start and goal junctions stand there. */
		constexpr double RouteEndEpsilon = 1e-9;

		/** A wall heading this close to a sampled heading would duplicate its junction. */
		constexpr double DuplicateHeadingEpsilon = 1e-6;

		/** FJunction::SlideParameter at the left end, the middle and the right end of the inset cross-section. */
		constexpr double LeftSlideParameter = 0.;
		constexpr double MiddleSlideParameter = 0.5;
		constexpr double RightSlideParameter = 1.;

		/** Least distance from the last station site to the route's end, in spacings. */
		constexpr double MinEndGapInSpacings = 0.5;

		/** Where a station goes: an arc length, and whether a route vertex put it there. */
		struct FStationSite
		{
			double ArcLength = 0.;
			bool bAtVertex = false;
		};

		/**
		 * FinerPositions rounded up to the next k (Positions - 1) + 1, the counts whose even spread holds every one of Positions evenly spread
		 * positions; for a lone position, which sits in the middle, the next odd count. Positions is at least 1, and FinerPositions is above it.
		 */
		constexpr int32 GetFinerPositionCount(const int32 Positions, const int32 FinerPositions)
		{
			const int32 Intervals = Positions > 1 ? Positions - 1 : 2;
			return FMath::DivideAndRoundUp(FMath::Max(FinerPositions - 1, 0), Intervals) * Intervals + 1;
		}
	}

	double FJunctionChain::GetLength() const
	{
		double Length = 0.;
		for (const FArcPath& Word : Words)
		{
			Length += Word.GetLength();
		}

		return Length;
	}

	FRouteGeometry::FRouteGeometry(const TConstArrayView<FVector2D> InRoute)
		: Route(InRoute)
	{
		ArcLengths.Reserve(FMath::Max(1, InRoute.Num()));
		Directions.Reserve(FMath::Max(0, InRoute.Num() - 1));
		ArcLengths.Add(0.);
		for (int32 Index = 0; Index + 1 < InRoute.Num(); ++Index)
		{
			const FVector2D Delta = InRoute[Index + 1] - InRoute[Index];
			const double Length = Delta.Size();
			ArcLengths.Add(ArcLengths.Last() + Length);
			Directions.Add(Length > DegenerateLegLength ? Delta / Length : FVector2D::ZeroVector);
		}
	}

	double FRouteGeometry::GetSignedTurn(const int32 Vertex) const
	{
		const FVector2D& Incoming = Directions[Vertex - 1];
		const FVector2D& Outgoing = Directions[Vertex];
		if (Incoming.IsZero() || Outgoing.IsZero())
		{
			return 0.;
		}

		return FMath::Atan2(FVector2D::CrossProduct(Incoming, Outgoing), FVector2D::DotProduct(Incoming, Outgoing));
	}

	FStationLattice::FStationLattice(const FNavDrivablePathPlanParams& InParams)
		: Params(InParams)
	{
		const double HeadingSpread = FMath::DegreesToRadians(static_cast<double>(InParams.HeadingSpreadInDegrees));
		// A lone position sits at the middle of the cross-section.
		PositionStep = InParams.PositionsPerStation > 1 ? 1. / (InParams.PositionsPerStation - 1) : MiddleSlideParameter;
		HeadingStep = InParams.HeadingsPerStation > 1 ? HeadingSpread / (InParams.HeadingsPerStation - 1) : HeadingSpread;
	}

	void FStationLattice::PlaceStationSites(const FRouteGeometry& Route
		, const double Spacing
		, const double CornerAngleInRadians
		, TArray<FStation>& OutStations)
	{
		OutStations.Reset();
		const double Total = Route.GetLength();
		if (Route.Route.Num() < MinRoutePointCount || Spacing <= 0. || Total <= RouteEndEpsilon)
		{
			return;
		}

		if (Total / Spacing > MaxStationSitesPerRoute)
		{
			UE_LOGF(LogNavDrivablePath, Warning, "PlaceStationSites refused a spacing of %f on a route %f long: over %d sites; no station is placed."
				, Spacing, Total, MaxStationSitesPerRoute);
			return;
		}

		TArray<FStationSite> Sites;
		for (double ArcLength = Spacing; ArcLength < Total - MinEndGapInSpacings * Spacing; ArcLength += Spacing)
		{
			Sites.Add(FStationSite{ ArcLength, false });
		}

		for (int32 Vertex = 1; Vertex + 1 < Route.Route.Num(); ++Vertex)
		{
			if (FMath::Abs(Route.GetSignedTurn(Vertex)) >= CornerAngleInRadians)
			{
				Sites.Add(FStationSite{ Route.ArcLengths[Vertex], true });
			}
		}

		Algo::SortBy(Sites, [](const FStationSite& Site) { return Site.ArcLength; });
		double LastArcLength = -TNumericLimits<double>::Max();
		bool bLastAtVertex = false;
		int32 Segment = 0;
		for (const FStationSite& Site : Sites)
		{
			const double ArcLength = Site.ArcLength;
			if (ArcLength <= RouteEndEpsilon || ArcLength >= Total - RouteEndEpsilon)
			{
				continue;
			}

			// The segment that ends at a vertex owns the vertex, so a vertex site takes the bisector below.
			while (Segment + 2 < Route.ArcLengths.Num() && Route.ArcLengths[Segment + 1] < ArcLength)
			{
				++Segment;
			}

			FVector2D Tangent = Route.Directions[Segment];
			if (Tangent.IsZero())
			{
				continue;
			}

			if (ArcLength - LastArcLength < MergeFraction * Spacing)
			{
				// Two sites merge into one station; a vertex site keeps the corner's bisector heading, so it replaces a plain one.
				if (!Site.bAtVertex || bLastAtVertex)
				{
					continue;
				}

				OutStations.Pop(EAllowShrinking::No);
			}

			LastArcLength = ArcLength;
			bLastAtVertex = Site.bAtVertex;
			const double SegmentLength = Route.ArcLengths[Segment + 1] - Route.ArcLengths[Segment];
			const FVector2D Center = FMath::Lerp(Route.Route[Segment]
				, Route.Route[Segment + 1]
				, (ArcLength - Route.ArcLengths[Segment]) / SegmentLength);
			const bool bAtVertex = FMath::Abs(ArcLength - Route.ArcLengths[Segment + 1]) <= RouteEndEpsilon;
			if (bAtVertex && Segment + 1 < Route.Directions.Num() && !Route.Directions[Segment + 1].IsZero())
			{
				// A hairpin's legs cancel, and the incoming direction stands in.
				const FVector2D Bisector = Tangent + Route.Directions[Segment + 1];
				const double BisectorLength = Bisector.Size();
				if (BisectorLength > DegenerateLegLength)
				{
					Tangent = Bisector / BisectorLength;
				}
			}

			FStation& Station = OutStations.AddDefaulted_GetRef();
			Station.ArcLength = ArcLength;
			Station.HeadingInRadians = FMath::Atan2(Tangent.Y, Tangent.X);
			Station.CrossSection.RouteLocation = Center;
			Station.CrossSection.Left = Center;
			Station.CrossSection.Right = Center;
		}
	}

	double FStationLattice::PathLengthLowerBound(const FDirectedLocation2D& From, const FDirectedLocation2D& To, const double Radius)
	{
		const double HeadingChange = FMath::Abs(FMath::FindDeltaAngleRadians(From.GetHeadingInRadians(), To.GetHeadingInRadians()));
		return FMath::Max(FVector2D::Distance(From.Location, To.Location), Radius * HeadingChange);
	}

	void FStationLattice::Reset(const FDirectedLocation2D& Start, const FDirectedLocation2D& Goal, const double InRouteLength)
	{
		Stations.Reset();
		Junctions.Reset();
		StationJunctions.Reset();
		StationPredecessors.Reset();
		GoalPredecessors = FNeighborStations();
		StationCrossSectionLowerBoundsToGoal.Reset();
		StationCrossSectionLowerBoundsFromStart.Reset();
		RouteLength = InRouteLength;

		FJunction& StartJunction = Junctions.AddDefaulted_GetRef();
		StartJunction.Location = Start;

		FJunction& GoalJunction = Junctions.AddDefaulted_GetRef();
		GoalJunction.Location = Goal;
	}

	void FStationLattice::AddStation(const FStation& Station)
	{
		const int32 StationIndex = Stations.Add(Station);
		FJunctionRange& Range = StationJunctions.AddDefaulted_GetRef();
		Range.First = Junctions.Num();

		const double Width = Station.GetWidth();
		const double Margin = FMath::Min(FMath::Max(0.f, Params.WallMarginInRadii) * Params.MinTurnRadius, MaxMarginFraction * Width);
		const double Inset = Width > UE_DOUBLE_SMALL_NUMBER ? Margin / Width : 0.;
		const FVector2D SlideStart = FMath::Lerp(Station.CrossSection.Left, Station.CrossSection.Right, Inset);
		const FVector2D SlideEnd = FMath::Lerp(Station.CrossSection.Left, Station.CrossSection.Right, 1. - Inset);
		// A station the start has an edge to may sample its positions more finely (StartStationPositions): near the start few of them lie on a
		// word under a circle. The start's edges reach the stations so far as they reach the final list's, since its successors are a prefix of
		// the stations. The count is rounded up so the finer positions keep the station's own. The refinement still steps by the lattice's own
		// PositionStep.
		const bool bFinerStartStation = Params.StartStationPositions > Params.PositionsPerStation
			&& StationIndex < GetSuccessorStations(INDEX_NONE).Num;
		const int32 StationPositions = FMath::Max(1, Params.PositionsPerStation);
		const int32 NumPositions = Width <= UE_DOUBLE_SMALL_NUMBER ? 1
			: (bFinerStartStation ? GetFinerPositionCount(StationPositions, Params.StartStationPositions) : StationPositions);
		const double StationPositionStep = bFinerStartStation && NumPositions > 1 ? 1. / (NumPositions - 1) : PositionStep;
		const int32 NumHeadings = FMath::Max(1, Params.HeadingsPerStation);
		// The sampled headings are centered on the station heading, so the middle index is fractional for an even count.
		const double MiddleHeadingIndex = 0.5 * (NumHeadings - 1);
		const auto SampledHeading = [&Station, MiddleHeadingIndex, this](const int32 HeadingIndex)
		{
			return Station.HeadingInRadians + (HeadingIndex - MiddleHeadingIndex) * HeadingStep;
		};

		for (int32 PositionIndex = 0; PositionIndex < NumPositions; ++PositionIndex)
		{
			const double SlideParameter = NumPositions == 1 ? MiddleSlideParameter : PositionIndex * StationPositionStep;
			for (int32 HeadingIndex = 0; HeadingIndex < NumHeadings; ++HeadingIndex)
			{
				Junctions.Emplace(StationIndex, SlideStart, SlideEnd, SlideParameter, SampledHeading(HeadingIndex));
			}
		}

		if (Params.bWallHeadings && NumPositions > 1)
		{
			// Optimal junctions lie on walls, tangent to them (Jacobs and Canny 1992); the tangent that points along the route is kept.
			const FVector2D Forward(FMath::Cos(Station.HeadingInRadians), FMath::Sin(Station.HeadingInRadians));
			const TOptional<FVector2D>* const WallNormals[2] = { &Station.LeftWallNormal, &Station.RightWallNormal };
			for (int32 Side = 0; Side < 2; ++Side)
			{
				if (!WallNormals[Side]->IsSet())
				{
					continue;
				}

				const FVector2D& Normal = WallNormals[Side]->GetValue();
				FVector2D Along(-Normal.Y, Normal.X);
				if (FVector2D::DotProduct(Along, Forward) < 0.)
				{
					Along = -Along;
				}

				// A wall parallel to the route gives the station heading itself, which the middle of an odd spread already sampled.
				const double WallHeading = FMath::Atan2(Along.Y, Along.X);
				bool bSampled = false;
				for (int32 HeadingIndex = 0; HeadingIndex < NumHeadings && !bSampled; ++HeadingIndex)
				{
					bSampled = FMath::Abs(FMath::FindDeltaAngleRadians(WallHeading, SampledHeading(HeadingIndex))) < DuplicateHeadingEpsilon;
				}

				if (!bSampled)
				{
					Junctions.Emplace(StationIndex, SlideStart, SlideEnd, Side == 0 ? LeftSlideParameter : RightSlideParameter, WallHeading);
				}
			}
		}

		Range.Num = Junctions.Num() - Range.First;
	}

	FStationLattice::FNeighbors FStationLattice::GetSuccessors(const int32 JunctionIndex) const
	{
		FNeighbors Successors;
		if (JunctionIndex == GoalIndex)
		{
			return Successors;
		}

		const FNeighborStations SuccessorStations = GetSuccessorStations(Junctions[JunctionIndex].Station);
		Successors.EndJunction = SuccessorStations.bIncludesEnd ? GoalIndex : INDEX_NONE;
		if (SuccessorStations.Num > 0)
		{
			const FJunctionRange& LastRange = StationJunctions[SuccessorStations.First + SuccessorStations.Num - 1];
			Successors.FirstJunction = StationJunctions[SuccessorStations.First].First;
			Successors.NumJunctions = LastRange.First + LastRange.Num - Successors.FirstJunction;
		}

		return Successors;
	}

	FStationLattice::FNeighborStations FStationLattice::GetSuccessorStations(const int32 StationIndex) const
	{
		// The start behaves as the station before the first one.
		const double From = StationIndex == INDEX_NONE ? 0. : Stations[StationIndex].ArcLength;
		const double Reach = Params.EdgeReachInRadii * Params.MinTurnRadius;
		const int32 MaxAhead = FMath::Max(1, Params.MaxStationsAhead);
		FNeighborStations Successors;
		Successors.First = StationIndex + 1;
		bool bReachedEnd = true;
		for (int32 Next = StationIndex + 1; Next < Stations.Num(); ++Next)
		{
			const int32 Ahead = Next - StationIndex;
			// The next station is always a successor, so a route longer than the reach stays connected.
			if (Ahead > 1 && Stations[Next].ArcLength - From > Reach)
			{
				bReachedEnd = false;
				break;
			}

			Successors.Num = Ahead;
			if (Ahead >= MaxAhead)
			{
				bReachedEnd = Next == Stations.Num() - 1;
				break;
			}
		}

		Successors.bIncludesEnd = bReachedEnd || RouteLength - From <= Reach;
		return Successors;
	}

	FStationLattice::FNeighbors FStationLattice::GetPredecessors(const int32 JunctionIndex) const
	{
		FNeighbors Predecessors;
		if (JunctionIndex == StartIndex)
		{
			return Predecessors;
		}

		const FNeighborStations PredecessorStations = GetPredecessorStations(Junctions[JunctionIndex].Station);
		Predecessors.EndJunction = PredecessorStations.bIncludesEnd ? StartIndex : INDEX_NONE;
		if (PredecessorStations.Num > 0)
		{
			const FJunctionRange& LastRange = StationJunctions[PredecessorStations.First + PredecessorStations.Num - 1];
			Predecessors.FirstJunction = StationJunctions[PredecessorStations.First].First;
			Predecessors.NumJunctions = LastRange.First + LastRange.Num - Predecessors.FirstJunction;
		}

		return Predecessors;
	}

	FStationLattice::FNeighborStations FStationLattice::GetPredecessorStations(const int32 StationIndex) const
	{
		check(StationPredecessors.Num() == Stations.Num());
		return StationIndex == INDEX_NONE ? GoalPredecessors : StationPredecessors[StationIndex];
	}

	void FStationLattice::BuildStationTables()
	{
		BuildPredecessorStations();
		BuildCrossSectionLowerBoundsToGoal();
		BuildCrossSectionLowerBoundsFromStart();
	}

	void FStationLattice::BuildPredecessorStations()
	{
		StationPredecessors.Reset();
		StationPredecessors.SetNum(Stations.Num());
		GoalPredecessors = FNeighborStations();
		// Appends a predecessor to a range. Predecessors register in increasing order and a successor range is a prefix of the
		// stations ahead, so every range stays contiguous.
		const auto Register = [](FNeighborStations& InOutRange, const int32 Predecessor)
		{
			if (Predecessor == INDEX_NONE)
			{
				InOutRange.bIncludesEnd = true;
				return;
			}

			check(InOutRange.Num == 0 || InOutRange.First + InOutRange.Num == Predecessor);
			InOutRange.First = InOutRange.Num == 0 ? Predecessor : InOutRange.First;
			++InOutRange.Num;
		};

		// The start registers as INDEX_NONE, the index GetSuccessorStations gives it.
		for (int32 Predecessor = INDEX_NONE; Predecessor < Stations.Num(); ++Predecessor)
		{
			const FNeighborStations Successors = GetSuccessorStations(Predecessor);
			for (int32 Next = Successors.First; Next < Successors.First + Successors.Num; ++Next)
			{
				Register(StationPredecessors[Next], Predecessor);
			}

			if (Successors.bIncludesEnd)
			{
				Register(GoalPredecessors, Predecessor);
			}
		}
	}

	template <typename DistanceToNeighborType>
	double FStationLattice::ChainedLowerBound(const FNeighborStations& Neighbors
		, const double BoundToEnd
		, const TConstArrayView<double> NeighborBounds
		, const DistanceToNeighborType& DistanceToNeighbor) const
	{
		double Bound = BoundToEnd;
		for (int32 Station = Neighbors.First; Station < Neighbors.First + Neighbors.Num; ++Station)
		{
			Bound = FMath::Min(Bound, DistanceToNeighbor(Stations[Station].CrossSection) + NeighborBounds[Station]);
		}

		return Bound;
	}

	void FStationLattice::BuildCrossSectionLowerBoundsToGoal()
	{
		const FVector2D& GoalLocation = Junctions[GoalIndex].Location.Location;
		StationCrossSectionLowerBoundsToGoal.SetNumUninitialized(Stations.Num());
		// Backwards, so every successor's bound exists when a station reads it; every station has a successor or the goal.
		for (int32 StationIndex = Stations.Num() - 1; StationIndex >= 0; --StationIndex)
		{
			const FStationCrossSection& Section = Stations[StationIndex].CrossSection;
			const FNeighborStations Successors = GetSuccessorStations(StationIndex);
			const double BoundToEnd = Successors.bIncludesEnd
				? Planar::DistancePointToSegment(GoalLocation, Section.Left, Section.Right)
				: TNumericLimits<double>::Max();
			const auto DistanceToNeighbor = [&Section](const FStationCrossSection& Next)
			{
				return Planar::DistanceSegmentToSegment(Section.Left, Section.Right, Next.Left, Next.Right);
			};

			StationCrossSectionLowerBoundsToGoal[StationIndex] = ChainedLowerBound(Successors
				, BoundToEnd
				, StationCrossSectionLowerBoundsToGoal
				, DistanceToNeighbor);
		}
	}

	void FStationLattice::BuildCrossSectionLowerBoundsFromStart()
	{
		const FVector2D& StartLocation = Junctions[StartIndex].Location.Location;
		StationCrossSectionLowerBoundsFromStart.SetNumUninitialized(Stations.Num());
		// Forwards, so every predecessor's bound exists when a station reads it; every station has a predecessor or the start.
		for (int32 StationIndex = 0; StationIndex < Stations.Num(); ++StationIndex)
		{
			const FStationCrossSection& Section = Stations[StationIndex].CrossSection;
			const FNeighborStations Predecessors = GetPredecessorStations(StationIndex);
			const double BoundToEnd = Predecessors.bIncludesEnd
				? Planar::DistancePointToSegment(StartLocation, Section.Left, Section.Right)
				: TNumericLimits<double>::Max();
			const auto DistanceToNeighbor = [&Section](const FStationCrossSection& Previous)
			{
				return Planar::DistanceSegmentToSegment(Previous.Left, Previous.Right, Section.Left, Section.Right);
			};

			StationCrossSectionLowerBoundsFromStart[StationIndex] = ChainedLowerBound(Predecessors
				, BoundToEnd
				, StationCrossSectionLowerBoundsFromStart
				, DistanceToNeighbor);
		}
	}

	double FStationLattice::GetCrossSectionLowerBoundToGoal(const int32 JunctionIndex) const
	{
		if (StationCrossSectionLowerBoundsToGoal.Num() != Stations.Num())
		{
			UE_LOGF(LogNavDrivablePath, Warning, "GetCrossSectionLowerBoundToGoal was called before BuildStationTables; the bound is unset.");
			return 0.;
		}

		if (JunctionIndex == GoalIndex)
		{
			return 0.;
		}

		const FJunction& Junction = Junctions[JunctionIndex];
		const FNeighborStations Successors = GetSuccessorStations(Junction.Station);
		const FVector2D& Location = Junction.Location.Location;
		const double BoundToEnd = Successors.bIncludesEnd
			? FVector2D::Distance(Location, Junctions[GoalIndex].Location.Location)
			: TNumericLimits<double>::Max();
		const auto DistanceToNeighbor = [&Location](const FStationCrossSection& Next)
		{
			return Planar::DistancePointToSegment(Location, Next.Left, Next.Right);
		};

		return ChainedLowerBound(Successors, BoundToEnd, StationCrossSectionLowerBoundsToGoal, DistanceToNeighbor);
	}

	double FStationLattice::GetCrossSectionLowerBoundFromStart(const int32 JunctionIndex) const
	{
		if (StationCrossSectionLowerBoundsFromStart.Num() != Stations.Num())
		{
			UE_LOGF(LogNavDrivablePath, Warning, "GetCrossSectionLowerBoundFromStart was called before BuildStationTables; the bound is unset.");
			return 0.;
		}

		if (JunctionIndex == StartIndex)
		{
			return 0.;
		}

		const FJunction& Junction = Junctions[JunctionIndex];
		const FNeighborStations Predecessors = GetPredecessorStations(Junction.Station);
		const FVector2D& Location = Junction.Location.Location;
		const double BoundToEnd = Predecessors.bIncludesEnd
			? FVector2D::Distance(Location, Junctions[StartIndex].Location.Location)
			: TNumericLimits<double>::Max();
		const auto DistanceToNeighbor = [&Location](const FStationCrossSection& Previous)
		{
			return Planar::DistancePointToSegment(Location, Previous.Left, Previous.Right);
		};

		return ChainedLowerBound(Predecessors, BoundToEnd, StationCrossSectionLowerBoundsFromStart, DistanceToNeighbor);
	}
}
