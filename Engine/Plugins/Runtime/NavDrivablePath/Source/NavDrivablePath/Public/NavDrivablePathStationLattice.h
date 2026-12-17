// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/HeapPop.h"
#include "Algo/HeapPush.h"
#include "Algo/Reverse.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathDubins.h"
#include "NavDrivablePathModule.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "NavDrivablePathTypes.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#define UE_API NAVDRIVABLEPATH_API

namespace UE::NavDrivablePath
{
	/** Holds a cross-section of free space normal to the route at one arc length, probed left and right. */
	struct FStation
	{
		double ArcLength = 0.;
		/** Points along the route there; at a route vertex, along the bisector of its two legs. */
		double HeadingInRadians = 0.;
		FStationCrossSection CrossSection;
		/** Unit normal of the wall that ended the probe on that side; unset when the probe ran out of range or left through a vertex. */
		TOptional<FVector2D> LeftWallNormal;
		TOptional<FVector2D> RightWallNormal;

		double GetWidth() const
		{
			return FVector2D::Distance(CrossSection.Left, CrossSection.Right);
		}
	};

	/** A state the path may pass through. A station junction slides along its station's inset cross-section. */
	struct FJunction
	{
		FJunction() = default;

		/** Builds a junction of station InStation at InSlideParameter along the inset cross-section InSlideStart-InSlideEnd, facing InHeading. */
		FJunction(const int32 InStation, const FVector2D& InSlideStart, const FVector2D& InSlideEnd, const double InSlideParameter
			, const double InHeading)
			: Location(FMath::Lerp(InSlideStart, InSlideEnd, InSlideParameter), InHeading)
			, SlideStart(InSlideStart)
			, SlideEnd(InSlideEnd)
			, SlideParameter(InSlideParameter)
			, Station(InStation)
		{
		}

		FDirectedLocation2D Location;
		FVector2D SlideStart = FVector2D::ZeroVector;
		FVector2D SlideEnd = FVector2D::ZeroVector;
		/** Position along SlideStart-SlideEnd; refinement moves it. */
		double SlideParameter = 0.;
		/** Indexes FStationLattice::GetStations; INDEX_NONE for the start and the goal. */
		int32 Station = INDEX_NONE;
		/** Marks a bound the getters have not computed yet; they test for a negative value. */
		static constexpr double UncachedLowerBound = -1.;
		/**
		 * Admissible estimates of the path length left to the goal and spent from the start, each the larger of the Dubins
		 * and the lattice bounds, cached by the planner.
		 */
		mutable double CostToGoalLowerBound = UncachedLowerBound;
		mutable double CostFromStartLowerBound = UncachedLowerBound;
	};

	/** Holds the path a search found: junction copies in driving order and the word between each consecutive pair. */
	struct FJunctionChain
	{
		TArray<FJunction> Junctions;
		TArray<FArcPath> Words;

		UE_API double GetLength() const;
	};

	/** Arc lengths and segment directions of a route polyline, which must outlive this. */
	struct FRouteGeometry
	{
		UE_API explicit FRouteGeometry(TConstArrayView<FVector2D> InRoute);

		double GetLength() const
		{
			return ArcLengths.Last();
		}

		/** Turn at an interior vertex, positive when the heading increases (a right turn in world space); zero when a leg is degenerate. */
		UE_API double GetSignedTurn(int32 Vertex) const;

		TConstArrayView<FVector2D> Route;
		/** Arc length at each vertex. */
		TArray<double> ArcLengths;
		/** Unit direction of each segment; zero for a degenerate one. */
		TArray<FVector2D> Directions;
	};

	/**
	 * Holds the stations of one route, their sampled junctions, and the edge rule between them. Junction 0 is the start, junction 1 the
	 * goal, then each station's junctions in station order. Build and search it on one thread: the bound each junction caches assumes it.
	 */
	struct FStationLattice
	{
		static constexpr int32 StartIndex = 0;
		static constexpr int32 GoalIndex = 1;

		/** The junctions across one junction's edges in one direction: a contiguous junction range, then the route end when it is one. */
		struct FNeighbors
		{
			int32 FirstJunction = 0;
			int32 NumJunctions = 0;
			/** Names the goal among successors or the start among predecessors; INDEX_NONE when that end is out of reach. */
			int32 EndJunction = INDEX_NONE;

			int32 Num() const
			{
				return NumJunctions + (EndJunction != INDEX_NONE ? 1 : 0);
			}

			/** Neighbor Index, the route end last. */
			int32 GetJunction(const int32 Index) const
			{
				return Index < NumJunctions ? FirstJunction + Index : EndJunction;
			}
		};

		/** InParams must outlive the lattice. */
		UE_API explicit FStationLattice(const FNavDrivablePathPlanParams& InParams);

		/**
		 * Stations every Spacing of arc length plus one at every interior vertex turning by at least CornerAngleInRadians; sites closer
		 * than a quarter spacing merge, a vertex site winning. Each station gets its arc length, heading and route location, its sides
		 * left at the route location for the caller to probe. Empty, with a warning, when Spacing would place over MaxStationSitesPerRoute sites.
		 */
		static UE_API void PlaceStationSites(const FRouteGeometry& Route, double Spacing, double CornerAngleInRadians, TArray<FStation>& OutStations);

		/** Any path that keeps a turning radius of at least Radius is as long as the chord at least, and as Radius times the heading change. */
		static UE_API double PathLengthLowerBound(const FDirectedLocation2D& From, const FDirectedLocation2D& To, double Radius);

		/** Clears everything and adds the start and goal junctions. InRouteLength decides when the goal is within reach. */
		UE_API void Reset(const FDirectedLocation2D& Start, const FDirectedLocation2D& Goal, double InRouteLength);

		/**
		 * Appends the station and its junctions: PositionsPerStation positions over the inset cross-section (on a station the start has an edge to,
		 * StartStationPositions when more, rounded up so the station's own positions stay) times HeadingsPerStation headings, plus one heading
		 * parallel to each wall (bWallHeadings) unless already sampled.
		 * Append in increasing arc length.
		 */
		UE_API void AddStation(const FStation& Station);

		TConstArrayView<FStation> GetStations() const
		{
			return Stations;
		}

		/** Start, goal, then every station's junctions in station order. */
		TConstArrayView<FJunction> GetJunctions() const
		{
			return Junctions;
		}

		/** Distance between sampled positions, as a fraction of the inset cross-section; half the segment for a lone position. */
		double GetPositionStep() const
		{
			return PositionStep;
		}

		/** Angle between sampled headings; the whole spread for a lone heading. */
		double GetHeadingStep() const
		{
			return HeadingStep;
		}

		/**
		 * Successors of a junction: every junction of the stations ahead within EdgeReachInRadii of arc length, at least the next one and
		 * at most MaxStationsAhead, then the goal once the stations ran out or the route's end lies within reach; none for the goal.
		 */
		UE_API FNeighbors GetSuccessors(int32 JunctionIndex) const;

		/** The junctions whose successors include the junction, the start last; none for the start. Valid once BuildStationTables ran. */
		UE_API FNeighbors GetPredecessors(int32 JunctionIndex) const;

		/**
		 * Builds what the search reads besides the junctions: the predecessor ranges and, per station, the chained cross-section lower
		 * bounds to the goal and from the start. Call once after the last AddStation.
		 */
		UE_API void BuildStationTables();

		/**
		 * Length no chain from the junction to the goal goes below, chained over cross-section distances in successor order; consistent
		 * across edges. 0 for the goal, and 0 with a warning before BuildStationTables ran.
		 */
		UE_API double GetCrossSectionLowerBoundToGoal(int32 JunctionIndex) const;

		/**
		 * Mirrors GetCrossSectionLowerBoundToGoal: the length no chain from the start to the junction goes below. 0 for the start, and 0
		 * with a warning before BuildStationTables ran.
		 */
		UE_API double GetCrossSectionLowerBoundFromStart(int32 JunctionIndex) const;

	private:
		/** A contiguous station range across one station's edges in one direction, and whether the route end on that side is in reach. */
		struct FNeighborStations
		{
			int32 First = 0;
			int32 Num = 0;
			bool bIncludesEnd = false;
		};

		struct FJunctionRange
		{
			int32 First = 0;
			int32 Num = 0;
		};

		/**
		 * Applies the successor rule to a station (INDEX_NONE for the start): the stations ahead within EdgeReachInRadii of arc length, at
		 * least the next one and at most MaxStationsAhead; the goal follows once the stations ran out or the route's end lies within reach.
		 */
		FNeighborStations GetSuccessorStations(int32 StationIndex) const;

		/** The stations whose successors include StationIndex, INDEX_NONE for the goal, read from the table BuildStationTables filled. */
		FNeighborStations GetPredecessorStations(int32 StationIndex) const;

		/**
		 * The least of BoundToEnd and, over the stations in Neighbors, DistanceToNeighbor of that station's cross-section plus
		 * NeighborBounds of it: one step of a chained bound, in either direction.
		 */
		template <typename DistanceToNeighborType>
		double ChainedLowerBound(const FNeighborStations& Neighbors
			, double BoundToEnd
			, TConstArrayView<double> NeighborBounds
			, const DistanceToNeighborType& DistanceToNeighbor) const;

		/** Inverts the successor rule into StationPredecessors and GoalPredecessors. */
		void BuildPredecessorStations();

		/** Sweeps toward the goal, each station pulling its bound from its successors; the goal is the base. */
		void BuildCrossSectionLowerBoundsToGoal();

		/** Sweeps from the start, each station pulling its bound from its predecessors; the start is the base. */
		void BuildCrossSectionLowerBoundsFromStart();

		const FNavDrivablePathPlanParams& Params;
		double RouteLength = 0.;
		/** Set by the constructor from PositionsPerStation. */
		double PositionStep = 0.;
		double HeadingStep = 0.;
		TArray<FStation> Stations;
		TArray<FJunction> Junctions;
		/** Junction range of each station; FJunction::Station indexes Stations, so AddStation and Reset are the only writers. */
		TArray<FJunctionRange> StationJunctions;
		/** The predecessor stations of each station, filled by BuildStationTables; empty before it ran. */
		TArray<FNeighborStations> StationPredecessors;
		/** The predecessor stations of the goal, filled by BuildStationTables. */
		FNeighborStations GoalPredecessors;
		/** Per station, the chained cross-section bound to the goal, filled by BuildStationTables; empty before it ran. */
		TArray<double> StationCrossSectionLowerBoundsToGoal;
		/** Per station, the chained cross-section bound from the start, filled by BuildStationTables; empty before it ran. */
		TArray<double> StationCrossSectionLowerBoundsFromStart;
	};

	/** Names the gate TStationLatticePlanner::Plan failed at, or Planned. */
	enum class EStationLatticePlanResult : uint8
	{
		Planned,
		/** Returned when the corner check rejects a route corner before any solve; GetBlockedLocation names the vertex. */
		CornerRejected,
		/** Returned when the route is too short, the search ran out or spent its budget, or the chain could not be built. */
		NoChain,
		/** Returned only after SetPause: the search reached the pause's limit before an end, and Resume goes on from there. */
		Paused,
	};

	/**
	 * Names the front of a lattice search that emptied with solve budget left, which proved no chain, and how far along the route it got.
	 * The station index holds for the route and the station spacing of that search only, on any free space.
	 */
	struct FEmptiedFront
	{
		/** Marks the front from the goal, for which a lower station index is farther. */
		bool bBackward = false;
		/** Indexes FStationLattice::GetStations: the station farthest from the front's origin that it closed a junction of; INDEX_NONE for none. */
		int32 FarthestClosedStation = INDEX_NONE;
	};

	/**
	 * Planner over the station lattice of a route inside a free space, the conformal lattice of McNaughton, Urmson, Dolan and Lee (2011)
	 * with Dubins words as edges. FreeSpaceType provides Probe, IsArcPathInside and GetSlopeCorrectedRadius as FPolygonFreeSpace declares
	 * them, queried from this thread only. The free space, the params and the stats must outlive the planner.
	 */
	template <typename FreeSpaceType>
	class TStationLatticePlanner final
	{
	public:
		TStationLatticePlanner(const FreeSpaceType& InFreeSpace
			, const FNavDrivablePathPlanParams& InParams
			, FNavDrivablePathPlanStats& InStats)
			: FreeSpace(InFreeSpace)
			, Params(InParams)
			, Stats(InStats)
			, Radius(InParams.MinTurnRadius)
			, HeuristicScale(FMath::Max(1., static_cast<double>(InParams.HeuristicScale)))
			, TurnLimits(InParams.GetWordTurnLimits())
			, Lattice(InParams)
		{
		}

		/**
		 * Plans from Start to Goal along Route, which needs MinRoutePointCount distinct points; calls Stats.ResetAttemptCounters first.
		 * Returns CornerRejected when the corner check rejects a route corner before any solve, NoChain when the search found none. On
		 * failure GetBlockedLocation names the rejected route vertex or the station next to where the search ran out; it stays unset when
		 * the solve budget ended the search, the route has no station, or a found chain failed after the search (GetReachedLocation then).
		 * EarlierEmptiedFront, valid as FEmptiedFront states, leads the search after the backward front's opening run: it advances alone
		 * until it empties again, meets the other front, closes a junction farther than it did then, or has spent as many solves as the
		 * budget has left. A stale one costs at most that many solves, and the chain found may differ within HeuristicScale. A paused
		 * search keeps it for Resume.
		 */
		EStationLatticePlanResult Plan(TConstArrayView<FVector2D> Route
			, const FDirectedLocation2D& Start
			, const FDirectedLocation2D& Goal
			, FJunctionChain& OutChain
			, TOptional<FEmptiedFront> EarlierEmptiedFront = {});

		/**
		 * Lets Plan and Resume stop the search between two open-list pops, returning Paused, once that call's search spent SolvesPerCall
		 * solves or the clock passed AtSeconds (FPlatformTime::Seconds, looked at every few pops); 0 turns either off. The search state is
		 * kept, so a caller can spread one attempt over several frames; the free space, the params and the stats must stay alive in between.
		 * The shortcut and refinement passes after a found chain run whole. A deadline in the stats (PlanDeadlineSeconds) is a time of day and
		 * runs on while the search is paused.
		 */
		void SetPause(const int32 SolvesPerCall, const double AtSeconds)
		{
			PauseSolvesPerCall = FMath::Max(SolvesPerCall, 0);
			PauseAtSeconds = AtSeconds;
		}

		/** Goes on with a search Plan or Resume paused; NoChain when none is paused. Returns as Plan does. */
		EStationLatticePlanResult Resume(FJunctionChain& OutChain);

		/** Ends a paused search as one out of solves ends: no chain, GetReachedLocation set from how far it got. Nothing when none is paused. */
		void EndPausedSearch()
		{
			if (Search.IsSet())
			{
				ReachedLocation = FindReachedLocation(Search->Forward);
				Search.Reset();
			}
		}

		/** True between a Paused result and the end of the search. */
		bool IsPaused() const
		{
			return Search.IsSet();
		}

		const FStationLattice& GetLattice() const
		{
			return Lattice;
		}

		const TOptional<FVector2D>& GetBlockedLocation() const
		{
			return BlockedLocation;
		}

		/**
		 * After a NoChain that names no blocked place (the solve budget or the plan's time ended the search, or the chain the search found still
		 * looped after its passes, FNavDrivablePathPlanStats::NumWordLoopChains): a junction the search from the start closed at the farthest
		 * station, the first in lattice order. For a found chain that is where the fronts met. Unset otherwise, and when that search closed
		 * nothing past the start.
		 */
		const TOptional<FDirectedLocation2D>& GetReachedLocation() const
		{
			return ReachedLocation;
		}

		/**
		 * After a NoChain whose found chain still looped after its passes (FNavDrivablePathPlanStats::NumWordLoopChains): where the first word
		 * past the turn limits starts, facing its heading there. Unset otherwise.
		 */
		const TOptional<FDirectedLocation2D>& GetLoopWordStart() const
		{
			return LoopWordStart;
		}

		/**
		 * That word's net turn in radians, positive where the heading increases, a right turn in world space, as Dubins::FWordSet::GetNetTurn
		 * counts it; 0 when GetLoopWordStart is unset.
		 */
		double GetLoopWordTurn() const
		{
			return LoopWordTurn;
		}

		/**
		 * Returns the front that emptied when the last Plan's search proved no chain; unset after a plan, a corner rejection, a spent budget,
		 * a spent plan time or an ended paused search.
		 */
		const TOptional<FEmptiedFront>& GetEmptiedFront() const
		{
			return LastEmptiedFront;
		}

		/**
		 * Scales the bound to the last junction in the shortcut pass, so the chain the pass returns costs at most this many times the least
		 * chain over the same junctions. On the 100 pairs of NavDrivablePath_OpenWorld, 1.1 spends 7300 solves where 1 spends 17500, and
		 * the paths are 0.007% longer in total.
		 */
		static constexpr double ShortcutHeuristicScale = 1.1;

	private:
		/** What an open-list entry's edge contributes to its cost: the chord-and-heading bound, the shortest word's length, or the fitting word's. */
		enum class EEdgeCost : uint8
		{
			LowerBound,
			ShortestWord,
			FittingWord,
		};

		/**
		 * Holds one open-list entry of a search front: one way of reaching Junction from Parent, with the cost the front knows so far.
		 * ShortcutJunctions keeps the same entries over a chain: Junction and Parent then index the chain's junctions, WordSet indexes its
		 * local word sets and fitting words, and it sets the key and the cost itself, with a penalty per word in the cost.
		 */
		struct FOpenEntry
		{
			/** Keys the heap: on a front, GetEstimatedTotalCost at the last push. */
			double EstimatedTotalCost = 0.;
			/** Path length from the front's origin to Junction through Parent; a lower bound until EdgeCost is FittingWord. */
			double CostFromOrigin = 0.;
			int32 Junction = INDEX_NONE;
			int32 Parent = INDEX_NONE;
			/** Indexes the word sets of the front or of ShortcutJunctions; INDEX_NONE until the pop at the bound built it. */
			int32 WordSet = INDEX_NONE;
			EEdgeCost EdgeCost = EEdgeCost::LowerBound;
		};

		/** Heap order of an open list: the lower estimate pops first. */
		struct FLowerEstimate
		{
			bool operator()(const FOpenEntry& A, const FOpenEntry& B) const
			{
				return A.EstimatedTotalCost < B.EstimatedTotalCost;
			}
		};

		/** ClosedCost of a junction no entry closed yet. */
		static constexpr double UnclosedCost = TNumericLimits<double>::Max();

		/** Word sets a front reserves up front, about 300 bytes each; a search that pops more edges at their bound grows the array. */
		static constexpr int32 MaxReservedWordSets = 512;

		/**
		 * One of the two fronts of SearchLattice: the search from one end of the route, with its open list, the cost each junction closed
		 * at, its parents toward the origin, and the word sets its entries built. The origin starts closed at no cost.
		 */
		struct FSearchFront
		{
			/**
			 * InOrigin is FStationLattice::StartIndex or GoalIndex; the front walks away from it. ReservedEntries sizes the open
			 * list and the word sets, which grow past it.
			 */
			FSearchFront(const int32 NumJunctions, const int32 InOrigin, const int32 ReservedEntries)
				: Origin(InOrigin)
				, bBackward(InOrigin == FStationLattice::GoalIndex)
			{
				ClosedCost.Init(UnclosedCost, NumJunctions);
				Parents.Init(INDEX_NONE, NumJunctions);
				Open.Reserve(ReservedEntries);
				WordSets.Reserve(FMath::Min(ReservedEntries, MaxReservedWordSets));
				ClosedCost[Origin] = 0.;
			}

			/** The lattice edge Entry stands for, in driving order: Parent -> Junction on the forward front, Junction -> Parent backward. */
			void GetEdge(const FOpenEntry& Entry, int32& OutFrom, int32& OutTo) const
			{
				OutFrom = bBackward ? Entry.Junction : Entry.Parent;
				OutTo = bBackward ? Entry.Parent : Entry.Junction;
			}

			/** The junctions the front walks on from Junction: successors forward, predecessors backward. */
			FStationLattice::FNeighbors GetNeighbors(const FStationLattice& InLattice, const int32 Junction) const
			{
				return bBackward ? InLattice.GetPredecessors(Junction) : InLattice.GetSuccessors(Junction);
			}

			bool HasClosed(const int32 Junction) const
			{
				return ClosedCost[Junction] < UnclosedCost;
			}

			/** Closes Entry's junction at the entry's cost and parent; Station is that junction's, INDEX_NONE for the start and the goal. */
			void Close(const FOpenEntry& Entry, const int32 Station)
			{
				ClosedCost[Entry.Junction] = Entry.CostFromOrigin;
				Parents[Entry.Junction] = Entry.Parent;
				if (IsStationFarther(Station, FarthestClosedStation))
				{
					FarthestClosedStation = Station;
				}
			}

			/** Returns true once the front closed a junction of a station farther from its origin than Station; INDEX_NONE stands for no station. */
			bool HasClosedBeyond(const int32 Station) const
			{
				return IsStationFarther(FarthestClosedStation, Station);
			}

			/**
			 * Returns true when Station lies farther from the front's origin than OtherStation: a lower index on the backward front.
			 * INDEX_NONE, no station, is the nearest.
			 */
			bool IsStationFarther(const int32 Station, const int32 OtherStation) const
			{
				if (Station == INDEX_NONE || OtherStation == INDEX_NONE)
				{
					return Station != INDEX_NONE;
				}

				return bBackward ? Station < OtherStation : Station > OtherStation;
			}

			const int32 Origin;
			/** The front from the goal, which walks predecessors. */
			const bool bBackward;
			TArray<FOpenEntry> Open;
			/** UnclosedCost until the junction closed; then the exact length of the front's chain to it. */
			TArray<double> ClosedCost;
			TArray<int32> Parents;
			/** An entry keeps its word set between its pops, one per edge popped at its bound, so no set is built twice. */
			TArray<Dubins::FWordSet> WordSets;
			/** Solves this front spent, which decides which front advances next. */
			int32 NumSolves = 0;
			/** Holds the station farthest from the origin that the front closed a junction of, set by Close; INDEX_NONE until then. */
			int32 FarthestClosedStation = INDEX_NONE;
			/** Set once the front expanded a junction other than its origin, so an edge at that end fits. */
			bool bExpandedBeyondOrigin = false;
		};

		/** The lattice edge From -> To, in driving order, where the two fronts' closed chains meet, and the full chain's length. */
		struct FMeetingEdge
		{
			int32 From = INDEX_NONE;
			int32 To = INDEX_NONE;
			double Cost = TNumericLimits<double>::Max();

			/** False until a meeting was recorded. */
			bool IsSet() const
			{
				return Cost < TNumericLimits<double>::Max();
			}
		};

		/** One search of SearchLattice, kept while it is paused: its two fronts, the best meeting so far, and whether the backward front's opening run is over. */
		struct FSearch
		{
			FSearch(const int32 NumJunctions, const int32 BackwardReserve)
				: Forward(NumJunctions, FStationLattice::StartIndex, NumJunctions)
				, Backward(NumJunctions, FStationLattice::GoalIndex, BackwardReserve)
			{
			}

			FSearchFront Forward;
			FSearchFront Backward;
			FMeetingEdge Best;
			bool bOpeningDone = false;
		};

		/** How SearchLattice ended its call. */
		enum class ESearchStatus : uint8
		{
			Found,
			NotFound,
			Paused,
		};

		/**
		 * The first route corner none of the sampled arcs through its vertex can turn, a pre-check at the base radius: consecutive
		 * same-direction turns within one radius form one corner of their summed angle. A corner it accepts may still fail the lattice.
		 */
		bool FindFirstTightCorner(const FRouteGeometry& Route, FVector2D& OutCorner) const;

		/**
		 * Returns true when every sampled arc through the corner formed by route vertices First to Last, turning by SignedTurn in
		 * total, lacks room on one of its legs; a corner under CornerAngleInDegrees is never tight.
		 */
		bool IsCornerTooTight(const FRouteGeometry& Route, int32 First, int32 Last, double SignedTurn) const;

		/**
		 * True when the arc end on leg LegIndex, Radius sin |SignedAngle| from CornerVertex, has less than Radius (1 - cos |SignedAngle|)
		 * of free space on the outside of the turn; a positive angle turns right. An end past the leg's far vertex is not judged.
		 */
		bool IsLegBlocked(const FRouteGeometry& Route, int32 LegIndex, int32 CornerVertex, double SignedAngle) const;

		/** Probes both sides of the station, ProbeRangeInRadii far, and records where the probes ended and the walls that ended them. */
		void ProbeStation(FStation& InOutStation) const;

		/**
		 * The larger of the obstacle-free Dubins length to the goal and the lattice's chained cross-section bound, cached on
		 * the junction; 0 for the goal. Admissible: a fitting word at any slope-corrected radius is longer than either.
		 */
		double GetCostToGoalLowerBound(int32 JunctionIndex) const;

		/** Mirrors GetCostToGoalLowerBound from the start: the backward front's full bound; 0 for the start. */
		double GetCostFromStartLowerBound(int32 JunctionIndex) const;

		/**
		 * Best-first search over the lattice from both ends at once, keyed by GetEstimatedTotalCost; the fronts meet over an edge whose far
		 * junction the other front closed. NotFound when no chain was found; OutEmptiedFront is then the front whose open list emptied with
		 * solve budget left, and unset when a spent budget or the plan's time ended the search. LeadingEmptiedFront, when set, advances alone
		 * first (Plan). Starts the search when none is paused (Search), and returns Paused at SetPause's limit with the search kept for the
		 * next call.
		 */
		ESearchStatus SearchLattice(TArray<int32>& OutJunctionIndices, TOptional<FEmptiedFront>& OutEmptiedFront);

		/** True when SetPause's limit is reached: this call's search solves, or the clock looked at every PauseCheckPops pops (Pops counts this call's). */
		bool IsPauseDue(int32 Pops) const;

		/** The rest of Plan once the stations are placed, and Resume: the search, then on success the chain and its passes. */
		EStationLatticePlanResult RunSearch(FJunctionChain& OutChain);

		/** The forward front's closed junction at the farthest station (GetReachedLocation); unset when it closed none past the start. */
		TOptional<FDirectedLocation2D> FindReachedLocation(const FSearchFront& Forward) const;

		/**
		 * Returns the bound Front keys Entry with: the forward front's GetCostToGoalLowerBound; the backward front's GetCostFromStartLowerBound
		 * once the entry's words are solved, else the lattice's chained bound, or the full one when an earlier entry into the junction built it.
		 */
		double GetLowerBoundToFarEnd(const FSearchFront& Front, const FOpenEntry& Entry) const;

		/**
		 * Returns the heap key of Entry on Front: its cost from the origin plus HeuristicScale times GetLowerBoundToFarEnd, or plus
		 * OtherFront's exact cost when that front closed the junction, which makes the key the full chain's length.
		 */
		double GetEstimatedTotalCost(const FSearchFront& Front, const FSearchFront& OtherFront, const FOpenEntry& Entry) const;

		/** Keys Entry with GetEstimatedTotalCost and pushes it on Front. */
		void Push(FSearchFront& Front, const FSearchFront& OtherFront, FOpenEntry Entry) const;

		/**
		 * One pop of Front: the entry is dropped when its junction closed or its word does not fit, pushed again when the next EEdgeCost stage
		 * raised its key, recorded in InOutBest when OtherFront closed its junction, and otherwise closed and expanded. Past the solve budget
		 * only entries that already hold their fitting word get through, so the list drains.
		 */
		void AdvanceFront(FSearchFront& Front, const FSearchFront& OtherFront, FMeetingEdge& InOutBest) const;

		/** Pushes an entry for every neighbor of Junction, closed on Front at Cost, that Front has not closed; counts the expansion. */
		void Expand(FSearchFront& Front, const FSearchFront& OtherFront, int32 Junction, double Cost) const;

		/**
		 * Returns the station the emptied front names as blocked: the one past the farthest it closed, in its direction, clamped to the
		 * stations; the first or last station when it closed none, and INDEX_NONE without stations.
		 */
		int32 GetBlockedStation(const FEmptiedFront& EmptiedFront) const;

		/**
		 * Search, shortcut and refinement solves of this attempt stay under MaxSolves, and the plan's time (Stats.PlanDeadlineSeconds, from
		 * MaxPlanMilliseconds) is not spent. Not a pure query: every PlanTimeCheckSolves solves it looks at the clock, and a time found spent
		 * latches Stats.bPlanTimeSpent for the rest of the call.
		 */
		bool HasSolveBudget() const
		{
			const int32 Spent = Stats.NumSolves + Stats.NumShortcutSolves + Stats.NumRefineSolves;
			if (Spent >= Params.MaxSolves)
			{
				return false;
			}

			if (Stats.PlanDeadlineSeconds > 0. && Spent >= NextDeadlineCheckSolves)
			{
				// Under the call's floor of solves, the next look is when it reaches it.
				const int32 CallSolves = Stats.NumFailedAttemptSolves + Spent;
				const int32 ToFloor = Params.PlanTimeMinSolves - CallSolves;
				NextDeadlineCheckSolves = Spent + (ToFloor > 0 ? ToFloor : FNavDrivablePathPlanParams::PlanTimeCheckSolves);
				Params.IsPlanTimeSpent(Stats, CallSolves);
			}

			return !Stats.bPlanTimeSpent;
		}

		/**
		 * HasSolveBudget's answer without a look at the clock: for the checks that tell a proven block from a search that ran out, which a clock
		 * look must not turn.
		 */
		bool IsWithinBudget() const
		{
			return Stats.NumSolves + Stats.NumShortcutSolves + Stats.NumRefineSolves < Params.MaxSolves && !Stats.bPlanTimeSpent;
		}

		/**
		 * One Dubins solve at Radius, solved again at the slope-corrected radius of the result when that is larger, and
		 * rejected when the second word needs a larger radius still; both skip words past Limits. Counts each solve in InOutCounter.
		 */
		bool SolveWord(const FDirectedLocation2D& From, const FDirectedLocation2D& To, const FWordTurnLimits& Limits, int32& InOutCounter, FArcPath& OutWord) const;

		/** SolveWord with the words at Radius already solved, for a caller that read their lengths before the containment tests. */
		bool SolveWord(const Dubins::FWordSet& WordsAtRadius, const FWordTurnLimits& Limits, int32& InOutCounter, FArcPath& OutWord) const;

		/**
		 * False when a word of Chain turns past TurnLimits: net, or in any one arc. OutWordIndex and OutNetTurn, when given, get the first such
		 * word's index and its net turn (radians, positive right).
		 */
		bool AreWordsWithinTurnLimits(const FJunctionChain& Chain, int32* OutWordIndex = nullptr, double* OutNetTurn = nullptr) const;

		/**
		 * Copies the junctions and solves the word between each consecutive pair again. Fails only if a word the search accepted no longer solves.
		 */
		bool BuildChain(TConstArrayView<int32> JunctionIndices, FJunctionChain& OutChain) const;

		/**
		 * Replaces the chain by a shorter one over its own junctions, any two of them joined by one word the free space accepts: its cost is
		 * at most ShortcutHeuristicScale times the least such chain's. Past the solve budget it uses the words solved until then. The result
		 * is never longer than the input by more than a millionth of a unit per word removed.
		 */
		void ShortcutJunctions(FJunctionChain& InOutChain) const;

		/**
		 * Coordinate descent on each interior junction over its whole slide segment, at half the lattice's sampling step, halving every iteration.
		 */
		void RefineJunctions(FJunctionChain& InOutChain) const;

		const FreeSpaceType& FreeSpace;
		const FNavDrivablePathPlanParams& Params;
		FNavDrivablePathPlanStats& Stats;
		const double Radius;
		/** The setting clamped to 1, since the setting's own clamp guards only the editor; below 1 the ordering is no faster. */
		const double HeuristicScale;
		/**
		 * The search may step through a loop that the shortcut pass then cuts out, such as one round a wall's end, so only the shortcut and refinement
		 * passes skip words past these; a chain that still holds one after them fails the attempt.
		 * By design its word is not solved again within them between the same two junctions (MaxWordNetTurnInDegrees says why); the caller plans
		 * to another goal instead.
		 */
		const FWordTurnLimits TurnLimits;
		FStationLattice Lattice;
		TOptional<FVector2D> BlockedLocation;
		/** Holds the front the last Plan's search emptied with solve budget left; unset otherwise. */
		TOptional<FEmptiedFront> LastEmptiedFront;
		/** Holds the EarlierEmptiedFront the last Plan got, which leads its search and the Resume calls that go on with it. */
		TOptional<FEmptiedFront> LeadingEmptiedFront;
		TOptional<FDirectedLocation2D> ReachedLocation;
		TOptional<FDirectedLocation2D> LoopWordStart;
		double LoopWordTurn = 0.;
		/** The search a Paused result left, for Resume; unset otherwise. */
		TOptional<FSearch> Search;
		/** SetPause's limits, and the search solves when the current call began. */
		int32 PauseSolvesPerCall = 0;
		double PauseAtSeconds = 0.;
		int32 CallStartSolves = 0;
		/** The attempt's solve count at which HasSolveBudget next looks at the clock. */
		mutable int32 NextDeadlineCheckSolves = 0;
		/** Open-list pops between two looks at the clock against PauseAtSeconds. */
		static constexpr int32 PauseCheckPops = 16;
	};

	template <typename FreeSpaceType>
	EStationLatticePlanResult TStationLatticePlanner<FreeSpaceType>::Plan(const TConstArrayView<FVector2D> Route
		, const FDirectedLocation2D& Start
		, const FDirectedLocation2D& Goal
		, FJunctionChain& OutChain
		, const TOptional<FEmptiedFront> EarlierEmptiedFront)
	{
		Stats.ResetAttemptCounters();
		BlockedLocation.Reset();
		LastEmptiedFront.Reset();
		LeadingEmptiedFront = EarlierEmptiedFront;
		ReachedLocation.Reset();
		LoopWordStart.Reset();
		LoopWordTurn = 0.;
		Search.Reset();
		NextDeadlineCheckSolves = 0;
		OutChain.Junctions.Reset();
		OutChain.Words.Reset();
		if (Route.Num() < MinRoutePointCount || Radius <= 0.)
		{
			return EStationLatticePlanResult::NoChain;
		}

		const FRouteGeometry RouteGeometry(Route);
		Lattice.Reset(Start, Goal, RouteGeometry.GetLength());
		FVector2D Corner;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::CornerCheck);
			if (FindFirstTightCorner(RouteGeometry, Corner))
			{
				BlockedLocation = Corner;
				return EStationLatticePlanResult::CornerRejected;
			}
		}

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::PlaceStations);
			// A long route gets its stations farther apart, so their count stays within MaxStations.
			const double Spacing = FMath::Max(Params.StationSpacingInRadii * Radius, RouteGeometry.GetLength() / FMath::Max(1, Params.MaxStations));
			TArray<FStation> Stations;
			FStationLattice::PlaceStationSites(RouteGeometry
				, Spacing
				, FMath::DegreesToRadians(static_cast<double>(Params.CornerAngleInDegrees))
				, Stations);
			for (FStation& Station : Stations)
			{
				ProbeStation(Station);
				Lattice.AddStation(Station);
			}

			Lattice.BuildStationTables();
		}

		Stats.NumStations = Lattice.GetStations().Num();
		Stats.NumJunctions = Lattice.GetJunctions().Num();
		return RunSearch(OutChain);
	}

	template <typename FreeSpaceType>
	EStationLatticePlanResult TStationLatticePlanner<FreeSpaceType>::Resume(FJunctionChain& OutChain)
	{
		OutChain.Junctions.Reset();
		OutChain.Words.Reset();
		if (!Search.IsSet())
		{
			return EStationLatticePlanResult::NoChain;
		}

		return RunSearch(OutChain);
	}

	template <typename FreeSpaceType>
	EStationLatticePlanResult TStationLatticePlanner<FreeSpaceType>::RunSearch(FJunctionChain& OutChain)
	{
		CallStartSolves = Stats.NumSolves;
		TArray<int32> JunctionIndices;
		ESearchStatus Status = ESearchStatus::NotFound;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::LatticeSearch);
			Status = SearchLattice(JunctionIndices, LastEmptiedFront);
		}

		if (Status == ESearchStatus::Paused)
		{
			return EStationLatticePlanResult::Paused;
		}

		if (Status == ESearchStatus::NotFound)
		{
			// The search names no emptied front, and so no block, when a spent budget or the plan's time ended it short of one, and no block
			// when it has no station to name; it names how far it got instead. SearchLattice keeps its search until here.
			const int32 BlockedStation = LastEmptiedFront.IsSet() ? GetBlockedStation(LastEmptiedFront.GetValue()) : INDEX_NONE;
			if (BlockedStation != INDEX_NONE)
			{
				BlockedLocation = Lattice.GetStations()[BlockedStation].CrossSection.RouteLocation;
			}
			else
			{
				ReachedLocation = FindReachedLocation(Search->Forward);
			}

			Search.Reset();
			return EStationLatticePlanResult::NoChain;
		}

		// A found chain that fails below names no block either: the search from the start's farthest junction stands in for it, so the search
		// is kept until the chain stands.
		const auto FailFoundChain = [this, &OutChain]()
		{
			ReachedLocation = FindReachedLocation(Search->Forward);
			Search.Reset();
			OutChain.Junctions.Reset();
			OutChain.Words.Reset();
			return EStationLatticePlanResult::NoChain;
		};

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::BuildChain);
			if (!BuildChain(JunctionIndices, OutChain))
			{
				return FailFoundChain();
			}
		}

		if (Params.bEnableShortcutPass)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::Shortcut);
			ShortcutJunctions(OutChain);
		}

		if (Params.NumRefineIterations > 0)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::Refine);
			RefineJunctions(OutChain);
		}

		// A search that spent its budget leaves its passes no solves to cut its loops out; the next attempt or corridor plans instead of a loop
		// being driven.
		int32 LoopWord = INDEX_NONE;
		double LoopTurn = 0.;
		if (!AreWordsWithinTurnLimits(OutChain, &LoopWord, &LoopTurn))
		{
			UE_LOGF(LogNavDrivablePath, Verbose, "A lattice chain still loops after its shortcut and refinement passes; the attempt fails.");
			++Stats.NumWordLoopChains;
			// Where the loop is, for the caller's log: the chain reached the goal, so GetReachedLocation, where the fronts met, does not place it.
			LoopWordStart = OutChain.Junctions[LoopWord].Location;
			LoopWordTurn = LoopTurn;
			return FailFoundChain();
		}

		Search.Reset();
		return EStationLatticePlanResult::Planned;
	}

	template <typename FreeSpaceType>
	double TStationLatticePlanner<FreeSpaceType>::GetCostToGoalLowerBound(const int32 JunctionIndex) const
	{
		if (JunctionIndex == FStationLattice::GoalIndex)
		{
			return 0.;
		}

		const FJunction& Junction = Lattice.GetJunctions()[JunctionIndex];
		if (Junction.CostToGoalLowerBound < 0.)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::Heuristic);
			const FDirectedLocation2D& Goal = Lattice.GetJunctions()[FStationLattice::GoalIndex].Location;
			const Dubins::FWordSet Words(Junction.Location, Goal, Radius);
			const double DubinsBound = Words.NumWords() > 0 ? Words.GetLength(0) : FVector2D::Distance(Junction.Location.Location, Goal.Location);
			Junction.CostToGoalLowerBound = FMath::Max(DubinsBound, Lattice.GetCrossSectionLowerBoundToGoal(JunctionIndex));
		}

		return Junction.CostToGoalLowerBound;
	}

	template <typename FreeSpaceType>
	double TStationLatticePlanner<FreeSpaceType>::GetCostFromStartLowerBound(const int32 JunctionIndex) const
	{
		if (JunctionIndex == FStationLattice::StartIndex)
		{
			return 0.;
		}

		const FJunction& Junction = Lattice.GetJunctions()[JunctionIndex];
		if (Junction.CostFromStartLowerBound < 0.)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::Heuristic);
			const FDirectedLocation2D& Start = Lattice.GetJunctions()[FStationLattice::StartIndex].Location;
			const Dubins::FWordSet Words(Start, Junction.Location, Radius);
			const double DubinsBound = Words.NumWords() > 0 ? Words.GetLength(0) : FVector2D::Distance(Start.Location, Junction.Location.Location);
			Junction.CostFromStartLowerBound = FMath::Max(DubinsBound, Lattice.GetCrossSectionLowerBoundFromStart(JunctionIndex));
		}

		return Junction.CostFromStartLowerBound;
	}

	template <typename FreeSpaceType>
	typename TStationLatticePlanner<FreeSpaceType>::ESearchStatus TStationLatticePlanner<FreeSpaceType>::SearchLattice(TArray<int32>& OutJunctionIndices
		, TOptional<FEmptiedFront>& OutEmptiedFront)
	{
		constexpr double OriginCost = 0.;
		// A front with nothing left reports a top below every key, so the other front's top alone decides the stop rule.
		constexpr double EmptyTop = -TNumericLimits<double>::Max();
		if (!Search.IsSet())
		{
			// The backward front's opening run pushes about the goal's predecessors; the forward front may walk the whole lattice.
			Search.Emplace(Lattice.GetJunctions().Num(), Lattice.GetPredecessors(FStationLattice::GoalIndex).Num());
			Expand(Search->Forward, Search->Backward, Search->Forward.Origin, OriginCost);
			Expand(Search->Backward, Search->Forward, Search->Backward.Origin, OriginCost);
		}

		FSearchFront& Forward = Search->Forward;
		FSearchFront& Backward = Search->Backward;
		FMeetingEdge& Best = Search->Best;
		OutEmptiedFront.Reset();
		int32 Pops = 0;
		// The backward front's opening run proves an edge into the goal fits before the forward front spends anything: it advances
		// alone until it expands a junction beyond the goal, meets the forward front, or empties, which fails a goal blocked within its
		// own junction's edges. A pause between two pops keeps every list as it was, so the search goes on from there.
		while (!Search->bOpeningDone)
		{
			// The plan's time spent ends the search at once: draining the fronts would only cost more time (MaxPlanMilliseconds).
			if (Backward.Open.IsEmpty() || Backward.bExpandedBeyondOrigin || Best.IsSet() || Stats.bPlanTimeSpent)
			{
				Search->bOpeningDone = true;
				break;
			}

			if (IsPauseDue(++Pops))
			{
				return ESearchStatus::Paused;
			}

			AdvanceFront(Backward, Forward, Best);
		}

		while (true)
		{
			const bool bForwardEmpty = Forward.Open.IsEmpty();
			const bool bBackwardEmpty = Backward.Open.IsEmpty();
			// A front that empties before any meeting, with budget to solve, closed everything its end reaches and solved every edge
			// out of that set, so no chain exists. Past the budget the lists drain unsolved, so an empty front proves nothing and the
			// other front runs on: its fitting words still meet without a solve. After a meeting, the other front may still hold a cheaper one.
			const bool bBothEmpty = bForwardEmpty && bBackwardEmpty;
			const bool bOneEmptyBeforeAnyMeeting = (bForwardEmpty || bBackwardEmpty) && !Best.IsSet() && IsWithinBudget();
			if (bBothEmpty || bOneEmptyBeforeAnyMeeting || Stats.bPlanTimeSpent)
			{
				break;
			}

			// At scale 1 every key is a lower bound on the chains through its entry, so a meeting no key undercuts is the shortest; a
			// larger scale inflates the keys and stops sooner, within the scale.
			const double ForwardTop = bForwardEmpty ? EmptyTop : Forward.Open[0].EstimatedTotalCost;
			const double BackwardTop = bBackwardEmpty ? EmptyTop : Backward.Open[0].EstimatedTotalCost;
			if (Best.Cost <= FMath::Max(ForwardTop, BackwardTop))
			{
				break;
			}

			if (IsPauseDue(++Pops))
			{
				return ESearchStatus::Paused;
			}

			// The forward front advances alone until it spent ForwardSolvesBeforeFrontsTakeTurns, so a plan it can finish costs what it
			// alone costs; then the fronts take turns, the one with fewer solves next, so a block near either end empties that front after
			// about one layer of edges.
			const bool bFrontsTakeTurns = Forward.NumSolves >= Params.ForwardSolvesBeforeFrontsTakeTurns;
			bool bForwardTurn = bBackwardEmpty || !bFrontsTakeTurns || Forward.NumSolves <= Backward.NumSolves;
			// The front an earlier search over these stations emptied goes first: while the corridor is still blocked it empties again
			// at the cost of one front. It gives the turn back once it meets the other front, gets farther than it did then, or has spent
			// as many solves as the budget has left, so the other front can still spend as many.
			if (LeadingEmptiedFront.IsSet() && !Best.IsSet())
			{
				const FSearchFront& Leading = LeadingEmptiedFront->bBackward ? Backward : Forward;
				const bool bBudgetLeftCoversLeadingSolves = Leading.NumSolves < Params.MaxSolves - Stats.NumSolves;
				if (!Leading.Open.IsEmpty() && bBudgetLeftCoversLeadingSolves
					&& !Leading.HasClosedBeyond(LeadingEmptiedFront->FarthestClosedStation))
				{
					bForwardTurn = !LeadingEmptiedFront->bBackward;
				}
			}

			if (!bForwardEmpty && bForwardTurn)
			{
				AdvanceFront(Forward, Backward, Best);
			}
			else
			{
				AdvanceFront(Backward, Forward, Best);
			}
		}

		if (!Best.IsSet())
		{
			// Past the budget, or once the plan's time ended the search, the lists drained unsolved or were left, so an empty front proves
			// nothing and none is named. No look at the clock here: it must not turn a proven block into a search that ran out.
			if (IsWithinBudget())
			{
				const FSearchFront& Emptied = Forward.Open.IsEmpty() ? Forward : Backward;
				OutEmptiedFront = FEmptiedFront{ Emptied.bBackward, Emptied.FarthestClosedStation };
			}

			return ESearchStatus::NotFound;
		}

		// Forward parents lead from the edge back to the start; backward parents lead from it on to the goal.
		OutJunctionIndices.Reset();
		for (int32 JunctionIndex = Best.From; JunctionIndex != INDEX_NONE; JunctionIndex = Forward.Parents[JunctionIndex])
		{
			OutJunctionIndices.Add(JunctionIndex);
		}

		Algo::Reverse(OutJunctionIndices);
		for (int32 JunctionIndex = Best.To; JunctionIndex != INDEX_NONE; JunctionIndex = Backward.Parents[JunctionIndex])
		{
			OutJunctionIndices.Add(JunctionIndex);
		}

		return ESearchStatus::Found;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::IsPauseDue(const int32 Pops) const
	{
		if (PauseSolvesPerCall > 0 && Stats.NumSolves - CallStartSolves >= PauseSolvesPerCall)
		{
			return true;
		}

		return PauseAtSeconds > 0. && Pops % PauseCheckPops == 0 && FPlatformTime::Seconds() >= PauseAtSeconds;
	}

	template <typename FreeSpaceType>
	TOptional<FDirectedLocation2D> TStationLatticePlanner<FreeSpaceType>::FindReachedLocation(const FSearchFront& Forward) const
	{
		const TConstArrayView<FJunction> Junctions = Lattice.GetJunctions();
		int32 Best = INDEX_NONE;
		for (int32 JunctionIndex = 0; JunctionIndex < Junctions.Num(); ++JunctionIndex)
		{
			const int32 Station = Junctions[JunctionIndex].Station;
			if (Station == INDEX_NONE || !Forward.HasClosed(JunctionIndex))
			{
				continue;
			}

			if (Best == INDEX_NONE || Station > Junctions[Best].Station)
			{
				Best = JunctionIndex;
			}
		}

		return Best == INDEX_NONE ? TOptional<FDirectedLocation2D>() : TOptional<FDirectedLocation2D>(Junctions[Best].Location);
	}

	template <typename FreeSpaceType>
	double TStationLatticePlanner<FreeSpaceType>::GetLowerBoundToFarEnd(const FSearchFront& Front, const FOpenEntry& Entry) const
	{
		if (!Front.bBackward)
		{
			return GetCostToGoalLowerBound(Entry.Junction);
		}

		if (Entry.EdgeCost != EEdgeCost::LowerBound)
		{
			return GetCostFromStartLowerBound(Entry.Junction);
		}

		const double FullBound = Lattice.GetJunctions()[Entry.Junction].CostFromStartLowerBound;
		return FullBound >= 0. ? FullBound : Lattice.GetCrossSectionLowerBoundFromStart(Entry.Junction);
	}

	template <typename FreeSpaceType>
	double TStationLatticePlanner<FreeSpaceType>::GetEstimatedTotalCost(const FSearchFront& Front
		, const FSearchFront& OtherFront
		, const FOpenEntry& Entry) const
	{
		const double OtherCost = OtherFront.ClosedCost[Entry.Junction];
		if (OtherCost < UnclosedCost)
		{
			return Entry.CostFromOrigin + OtherCost;
		}

		return Entry.CostFromOrigin + HeuristicScale * GetLowerBoundToFarEnd(Front, Entry);
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::Push(FSearchFront& Front, const FSearchFront& OtherFront, FOpenEntry Entry) const
	{
		Entry.EstimatedTotalCost = GetEstimatedTotalCost(Front, OtherFront, Entry);
		Front.Open.Add(Entry);
		Algo::HeapPush(Front.Open, FLowerEstimate());
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::AdvanceFront(FSearchFront& Front, const FSearchFront& OtherFront, FMeetingEdge& InOutBest) const
	{
		// An estimate the next stage raises by no more than this keeps its place in the open list.
		constexpr double CostGrowthEpsilon = 1e-9;
		const TConstArrayView<FJunction> Junctions = Lattice.GetJunctions();
		FOpenEntry Entry;
		Algo::HeapPop(Front.Open, FLowerEstimate());
		Entry = Front.Open.Pop(EAllowShrinking::No);
		++Stats.NumOpenListPops;
		if (Front.HasClosed(Entry.Junction))
		{
			return;
		}

		if (Entry.EdgeCost != EEdgeCost::FittingWord)
		{
			if (!HasSolveBudget())
			{
				return;
			}

			// The parent closed before it generated this entry, so its cost is exact.
			const double ParentCost = Front.ClosedCost[Entry.Parent];
			int32 WordFrom = INDEX_NONE;
			int32 WordTo = INDEX_NONE;
			Front.GetEdge(Entry, WordFrom, WordTo);
			if (Entry.EdgeCost == EEdgeCost::LowerBound)
			{
				++Stats.NumEdgeWordSets;
				Entry.WordSet = Front.WordSets.Emplace(Junctions[WordFrom].Location, Junctions[WordTo].Location, Radius);
				const Dubins::FWordSet& Words = Front.WordSets[Entry.WordSet];
				if (Words.NumWords() == 0)
				{
					return;
				}

				Entry.EdgeCost = EEdgeCost::ShortestWord;
				Entry.CostFromOrigin = FMath::Max(Entry.CostFromOrigin, ParentCost + Words.GetLength(0));
				// The key may rise with the shortest word and, on the backward front, with the full bound its first pop asks for.
				const double Estimate = GetEstimatedTotalCost(Front, OtherFront, Entry);
				if (Estimate > Entry.EstimatedTotalCost + CostGrowthEpsilon)
				{
					Entry.EstimatedTotalCost = Estimate;
					Front.Open.Add(Entry);
					Algo::HeapPush(Front.Open, FLowerEstimate());
					return;
				}
			}

			FArcPath Word;
			const int32 SolvesBefore = Stats.NumSolves;
			const bool bFits = SolveWord(Front.WordSets[Entry.WordSet], FWordTurnLimits(), Stats.NumSolves, Word);
			Front.NumSolves += Stats.NumSolves - SolvesBefore;
			if (!bFits)
			{
				return;
			}

			Entry.EdgeCost = EEdgeCost::FittingWord;
			const double FittingWordCost = ParentCost + Word.GetLength();
			if (FittingWordCost > Entry.CostFromOrigin + CostGrowthEpsilon)
			{
				Entry.CostFromOrigin = FittingWordCost;
				Push(Front, OtherFront, Entry);
				return;
			}
		}

		// Since the other front closed the junction, the chains meet over this edge and it needs no closing here.
		const double OtherCost = OtherFront.ClosedCost[Entry.Junction];
		if (OtherCost < UnclosedCost)
		{
			const double ChainCost = Entry.CostFromOrigin + OtherCost;
			if (ChainCost < InOutBest.Cost)
			{
				Front.GetEdge(Entry, InOutBest.From, InOutBest.To);
				InOutBest.Cost = ChainCost;
			}

			return;
		}

		Front.Close(Entry, Junctions[Entry.Junction].Station);
		Expand(Front, OtherFront, Entry.Junction, Entry.CostFromOrigin);
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::Expand(FSearchFront& Front
		, const FSearchFront& OtherFront
		, const int32 Junction
		, const double Cost) const
	{
		++Stats.NumExpansions;
		if (Junction != Front.Origin)
		{
			Front.bExpandedBeyondOrigin = true;
		}

		const TConstArrayView<FJunction> Junctions = Lattice.GetJunctions();
		const FStationLattice::FNeighbors Neighbors = Front.GetNeighbors(Lattice, Junction);
		for (int32 Index = 0; Index < Neighbors.Num(); ++Index)
		{
			FOpenEntry Next;
			Next.Junction = Neighbors.GetJunction(Index);
			if (Front.HasClosed(Next.Junction))
			{
				continue;
			}

			Next.Parent = Junction;
			Next.CostFromOrigin = Cost
				+ FStationLattice::PathLengthLowerBound(Junctions[Junction].Location, Junctions[Next.Junction].Location, Radius);
			Push(Front, OtherFront, Next);
		}
	}

	template <typename FreeSpaceType>
	int32 TStationLatticePlanner<FreeSpaceType>::GetBlockedStation(const FEmptiedFront& EmptiedFront) const
	{
		const int32 NumStations = Lattice.GetStations().Num();
		if (NumStations == 0)
		{
			return INDEX_NONE;
		}

		// Reads the reach of a front that emptied with budget left: its list drained with every fitting word solved, so it closed all it reaches.
		const int32 Reached = EmptiedFront.FarthestClosedStation;
		if (EmptiedFront.bBackward)
		{
			return Reached == INDEX_NONE ? NumStations - 1 : FMath::Max(0, Reached - 1);
		}

		return Reached == INDEX_NONE ? 0 : FMath::Min(NumStations - 1, Reached + 1);
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::FindFirstTightCorner(const FRouteGeometry& Route, FVector2D& OutCorner) const
	{
		// Turns below this are the noise of collinear vertices and neither start nor split a group.
		constexpr double NegligibleTurn = 1e-6;
		int32 GroupFirst = INDEX_NONE;
		int32 GroupLast = INDEX_NONE;
		double GroupTurn = 0.;
		for (int32 Vertex = 1; Vertex + 1 < Route.Route.Num(); ++Vertex)
		{
			const double SignedTurn = Route.GetSignedTurn(Vertex);
			if (FMath::Abs(SignedTurn) < NegligibleTurn)
			{
				continue;
			}

			if (GroupFirst != INDEX_NONE)
			{
				const bool bTurnsTheOtherWay = (SignedTurn > 0.) != (GroupTurn > 0.);
				const bool bGroupSpansOverOneRadius = Route.ArcLengths[Vertex] - Route.ArcLengths[GroupFirst] > Radius;
				if (bTurnsTheOtherWay || bGroupSpansOverOneRadius)
				{
					if (IsCornerTooTight(Route, GroupFirst, GroupLast, GroupTurn))
					{
						OutCorner = Route.Route[GroupFirst];
						return true;
					}

					GroupFirst = INDEX_NONE;
				}
			}

			if (GroupFirst == INDEX_NONE)
			{
				GroupFirst = Vertex;
				GroupTurn = 0.;
			}

			GroupLast = Vertex;
			GroupTurn += SignedTurn;
		}

		if (GroupFirst != INDEX_NONE && IsCornerTooTight(Route, GroupFirst, GroupLast, GroupTurn))
		{
			OutCorner = Route.Route[GroupFirst];
			return true;
		}

		return false;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::IsCornerTooTight(const FRouteGeometry& Route
		, const int32 First
		, const int32 Last
		, const double SignedTurn) const
	{
		// Denser sampling accepted two more corners of the preset-map benchmark, both of which the lattice then failed to plan, so five
		// splits stand until a map shows a corridor the lattice plans after this check rejected it.
		constexpr int32 NumSplits = 5;
		const double Turn = FMath::Min(FMath::Abs(SignedTurn), UE_DOUBLE_PI);
		if (Turn < FMath::DegreesToRadians(static_cast<double>(Params.CornerAngleInDegrees)))
		{
			return false;
		}

		// The corner's legs are the segment into its first vertex and the segment out of its last one. An arc whose tangent at the vertex
		// is rotated by Split from the incoming leg needs Radius (1 - cos Split) of room outward from that leg at Radius sin Split before the
		// vertex, and the same of Turn - Split on the outgoing leg; the corner is too tight when every sampled split lacks it.
		const double Sign = SignedTurn > 0. ? 1. : -1.;
		for (int32 SplitIndex = 0; SplitIndex < NumSplits; ++SplitIndex)
		{
			const double Split = Turn * SplitIndex / (NumSplits - 1);
			if (!IsLegBlocked(Route, First - 1, First, Sign * Split) && !IsLegBlocked(Route, Last, Last, Sign * (Turn - Split)))
			{
				return false;
			}
		}

		return true;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::IsLegBlocked(const FRouteGeometry& Route
		, const int32 LegIndex
		, const int32 CornerVertex
		, const double SignedAngle) const
	{
		const double Angle = FMath::Abs(SignedAngle);
		const double Reach = Radius * FMath::Sin(Angle);
		const double Room = Radius * (1. - FMath::Cos(Angle));
		const double LegLength = Route.ArcLengths[LegIndex + 1] - Route.ArcLengths[LegIndex];
		if (Room <= Params.ContainmentTolerance || Reach > LegLength)
		{
			return false;
		}

		const FVector2D& LegDirection = Route.Directions[LegIndex];
		const bool bCornerAtLegEnd = CornerVertex == LegIndex + 1;
		const FVector2D ArcEnd = bCornerAtLegEnd ? Route.Route[LegIndex + 1] - LegDirection * Reach : Route.Route[LegIndex] + LegDirection * Reach;
		// A right turn increases the heading (FDirectedLocation2D), so its outside is the leg rotated by -90 degrees.
		const FVector2D Outward = SignedAngle > 0. ? FVector2D(LegDirection.Y, -LegDirection.X) : FVector2D(-LegDirection.Y, LegDirection.X);
		return FreeSpace.Probe(ArcEnd, Outward, Room).Distance < Room - Params.ContainmentTolerance;
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::ProbeStation(FStation& InOutStation) const
	{
		const double ProbeRange = Params.ProbeRangeInRadii * Radius;
		const FVector2D LeftDirection = Planar::LeftOfHeading(InOutStation.HeadingInRadians);
		const FVector2D& Center = InOutStation.CrossSection.RouteLocation;
		const FProbeResult Left = FreeSpace.Probe(Center, LeftDirection, ProbeRange);
		const FProbeResult Right = FreeSpace.Probe(Center, -LeftDirection, ProbeRange);
		InOutStation.CrossSection.Left = Center + LeftDirection * Left.Distance;
		InOutStation.CrossSection.Right = Center - LeftDirection * Right.Distance;
		InOutStation.LeftWallNormal = Left.WallNormal;
		InOutStation.RightWallNormal = Right.WallNormal;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::SolveWord(const FDirectedLocation2D& From
		, const FDirectedLocation2D& To
		, const FWordTurnLimits& Limits
		, int32& InOutCounter
		, FArcPath& OutWord) const
	{
		return SolveWord(Dubins::FWordSet(From, To, Radius), Limits, InOutCounter, OutWord);
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::SolveWord(const Dubins::FWordSet& WordsAtRadius
		, const FWordTurnLimits& Limits
		, int32& InOutCounter
		, FArcPath& OutWord) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::SolveWord);
		checkSlow(WordsAtRadius.GetRadius() == Radius);
		constexpr double RadiusGrowth = 1. + NegligibleRadiusGrowth;
		++InOutCounter;
		if (!Dubins::FindFirstWordInside(WordsAtRadius, FreeSpace, OutWord, Limits))
		{
			return false;
		}

		const double SlopeRadius = FreeSpace.GetSlopeCorrectedRadius(OutWord, Radius);
		if (SlopeRadius <= Radius * RadiusGrowth)
		{
			return true;
		}

		// The second word sweeps a different box; a steeper polygon under it would need a third radius, so it is rejected instead.
		++InOutCounter;
		if (!Dubins::SolveShortestPathInside(WordsAtRadius.GetFrom(), WordsAtRadius.GetTo(), SlopeRadius, FreeSpace, OutWord, Limits))
		{
			return false;
		}

		return FreeSpace.GetSlopeCorrectedRadius(OutWord, Radius) <= SlopeRadius * RadiusGrowth;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::BuildChain(const TConstArrayView<int32> JunctionIndices, FJunctionChain& OutChain) const
	{
		OutChain.Junctions.Reset(JunctionIndices.Num());
		OutChain.Words.Reset(JunctionIndices.Num() - 1);
		for (const int32 JunctionIndex : JunctionIndices)
		{
			OutChain.Junctions.Add(Lattice.GetJunctions()[JunctionIndex]);
		}

		for (int32 Index = 0; Index + 1 < OutChain.Junctions.Num(); ++Index)
		{
			FArcPath& Word = OutChain.Words.AddDefaulted_GetRef();
			// Unbounded, as the search solved it.
			if (!SolveWord(OutChain.Junctions[Index].Location, OutChain.Junctions[Index + 1].Location, FWordTurnLimits(), Stats.NumSolves, Word))
			{
				return false;
			}
		}

		return true;
	}

	template <typename FreeSpaceType>
	bool TStationLatticePlanner<FreeSpaceType>::AreWordsWithinTurnLimits(const FJunctionChain& Chain, int32* const OutWordIndex, double* const OutNetTurn) const
	{
		for (int32 WordIndex = 0; WordIndex < Chain.Words.Num(); ++WordIndex)
		{
			const FArcPath& Word = Chain.Words[WordIndex];
			double NetTurn = 0.;
			double LargestArcTurn = 0.;
			for (const FArcPath::FPrimitive& Primitive : Word.Primitives)
			{
				if (Primitive.Type == EArcPathPrimitive::Straight || Primitive.Radius <= 0.)
				{
					continue;
				}

				// An increasing heading is a right turn in world space.
				const double ArcTurn = Primitive.Length / Primitive.Radius;
				NetTurn += Primitive.Type == EArcPathPrimitive::TurnRight ? ArcTurn : -ArcTurn;
				LargestArcTurn = FMath::Max(LargestArcTurn, ArcTurn);
			}

			if (FMath::Abs(NetTurn) > TurnLimits.MaxNetTurn || LargestArcTurn > TurnLimits.MaxArcTurn)
			{
				if (OutWordIndex)
				{
					*OutWordIndex = WordIndex;
				}
				if (OutNetTurn)
				{
					*OutNetTurn = NetTurn;
				}
				return false;
			}
		}

		return true;
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::ShortcutJunctions(FJunctionChain& InOutChain) const
	{
		// An estimate the next stage raises by no more than this keeps its place in the open list.
		constexpr double CostGrowthEpsilon = 1e-9;
		// Every word costs its length plus this, so of two chains of one length the one with fewer words costs less, whatever the rounding.
		constexpr double LengthPenaltyPerWord = 1e-6;
		// A shorter chain has no junction to remove.
		constexpr int32 MinJunctionsToShortcut = 3;
		const int32 NumJunctions = InOutChain.Junctions.Num();
		if (NumJunctions < MinJunctionsToShortcut)
		{
			return;
		}

		const int32 LastJunction = NumJunctions - 1;
		const TConstArrayView<FJunction> Junctions = InOutChain.Junctions;
		const FDirectedLocation2D& LastLocation = Junctions[LastJunction].Location;

		// No chain from a junction to the last one costs less than the obstacle-free Dubins word between them, plus the penalty of one word.
		TArray<double> CostBoundsToLast;
		CostBoundsToLast.Init(0., NumJunctions);
		for (int32 Junction = 0; Junction < LastJunction; ++Junction)
		{
			const FDirectedLocation2D& From = Junctions[Junction].Location;
			const Dubins::FWordSet Words(From, LastLocation, Radius);
			const double ObstacleFreeLength = Words.NumWords() > 0
				? Words.GetLength(0)
				: FStationLattice::PathLengthLowerBound(From, LastLocation, Radius);
			CostBoundsToLast[Junction] = ObstacleFreeLength + LengthPenaltyPerWord;
		}

		// Runs a best-first search from the first junction over every pair of junctions in driving order, with the edge stages of AdvanceFront.
		// The bound is consistent, so the last junction closes at a cost within ShortcutHeuristicScale of the shortest chain's.
		TArray<double> ClosedCost;
		ClosedCost.Init(UnclosedCost, NumJunctions);
		TArray<int32> Parents;
		Parents.Init(INDEX_NONE, NumJunctions);
		// Names, per junction, the fitting word that closed it; INDEX_NONE stands for the chain's own word into it.
		TArray<int32> ClosingWords;
		ClosingWords.Init(INDEX_NONE, NumJunctions);
		TArray<FOpenEntry> Open;
		Open.Reserve(NumJunctions);
		// FOpenEntry::WordSet indexes both: an entry keeps its word set and its fitting word between its pops.
		TArray<Dubins::FWordSet> WordSets;
		TArray<FArcPath> FittingWords;

		const auto PushEntry = [&Open, &CostBoundsToLast](FOpenEntry Entry)
		{
			Entry.EstimatedTotalCost = Entry.CostFromOrigin + ShortcutHeuristicScale * CostBoundsToLast[Entry.Junction];
			Open.Add(Entry);
			Algo::HeapPush(Open, FLowerEstimate());
		};

		// The first junction enters as a solved entry at no cost, so the loop closes and expands it like the others.
		FOpenEntry FirstEntry;
		FirstEntry.Junction = 0;
		FirstEntry.EdgeCost = EEdgeCost::FittingWord;
		PushEntry(FirstEntry);
		while (!Open.IsEmpty() && ClosedCost[LastJunction] >= UnclosedCost)
		{
			Algo::HeapPop(Open, FLowerEstimate());
			FOpenEntry Entry = Open.Pop(EAllowShrinking::No);
			if (ClosedCost[Entry.Junction] < UnclosedCost)
			{
				continue;
			}

			if (Entry.EdgeCost != EEdgeCost::FittingWord)
			{
				// Past the budget only the solved entries get through. The chain's own words are among them, so the last junction still closes.
				if (!HasSolveBudget())
				{
					continue;
				}

				const double CostBeforeWord = ClosedCost[Entry.Parent] + LengthPenaltyPerWord;
				if (Entry.EdgeCost == EEdgeCost::LowerBound)
				{
					Entry.WordSet = WordSets.Emplace(Junctions[Entry.Parent].Location, Junctions[Entry.Junction].Location, Radius);
					FittingWords.AddDefaulted();
					if (WordSets[Entry.WordSet].NumWords() == 0)
					{
						continue;
					}

					Entry.EdgeCost = EEdgeCost::ShortestWord;
					const double ShortestWordCost = CostBeforeWord + WordSets[Entry.WordSet].GetLength(0);
					if (ShortestWordCost > Entry.CostFromOrigin + CostGrowthEpsilon)
					{
						Entry.CostFromOrigin = ShortestWordCost;
						PushEntry(Entry);
						continue;
					}
				}

				// A shortcut word skips words past TurnLimits, so a loop the search stepped through is cut out; the chain's own words are kept as they are.
				FArcPath& Word = FittingWords[Entry.WordSet];
				if (!SolveWord(WordSets[Entry.WordSet], TurnLimits, Stats.NumShortcutSolves, Word))
				{
					continue;
				}

				Entry.EdgeCost = EEdgeCost::FittingWord;
				const double FittingWordCost = CostBeforeWord + Word.GetLength();
				if (FittingWordCost > Entry.CostFromOrigin + CostGrowthEpsilon)
				{
					Entry.CostFromOrigin = FittingWordCost;
					PushEntry(Entry);
					continue;
				}
			}

			ClosedCost[Entry.Junction] = Entry.CostFromOrigin;
			Parents[Entry.Junction] = Entry.Parent;
			ClosingWords[Entry.Junction] = Entry.WordSet;
			const double CostBeforeNextWord = Entry.CostFromOrigin + LengthPenaltyPerWord;
			for (int32 Next = Entry.Junction + 1; Next < NumJunctions; ++Next)
			{
				if (ClosedCost[Next] < UnclosedCost)
				{
					continue;
				}

				FOpenEntry NextEntry;
				NextEntry.Junction = Next;
				NextEntry.Parent = Entry.Junction;
				if (Next == Entry.Junction + 1)
				{
					// The chain's own word to the next junction needs no solve.
					NextEntry.EdgeCost = EEdgeCost::FittingWord;
					NextEntry.CostFromOrigin = CostBeforeNextWord + InOutChain.Words[Entry.Junction].GetLength();
				}
				else
				{
					NextEntry.CostFromOrigin = CostBeforeNextWord
						+ FStationLattice::PathLengthLowerBound(Junctions[Entry.Junction].Location, Junctions[Next].Location, Radius);
				}

				PushEntry(NextEntry);
			}
		}

		// Checks that the last junction closed, which the chain's own words guarantee without a solve.
		checkSlow(ClosedCost[LastJunction] < UnclosedCost);
		// Keeps the input when the scaled bound closed the last junction over a chain that is no shorter; both costs count the penalties.
		if (ClosedCost[LastJunction] >= InOutChain.GetLength() + LastJunction * LengthPenaltyPerWord)
		{
			return;
		}

		FJunctionChain ShortenedChain;
		for (int32 Junction = LastJunction; Junction != INDEX_NONE; Junction = Parents[Junction])
		{
			ShortenedChain.Junctions.Add(InOutChain.Junctions[Junction]);
			if (Parents[Junction] != INDEX_NONE)
			{
				const int32 ClosingWord = ClosingWords[Junction];
				ShortenedChain.Words.Add(MoveTemp(ClosingWord != INDEX_NONE ? FittingWords[ClosingWord] : InOutChain.Words[Parents[Junction]]));
			}
		}

		Algo::Reverse(ShortenedChain.Junctions);
		Algo::Reverse(ShortenedChain.Words);
		InOutChain = MoveTemp(ShortenedChain);
	}

	template <typename FreeSpaceType>
	void TStationLatticePlanner<FreeSpaceType>::RefineJunctions(FJunctionChain& InOutChain) const
	{
		// A move must shorten the two adjacent words by more than this to be taken.
		constexpr double ImprovementEpsilon = 1e-9;
		// Each pass halves the step, starting at half the lattice's spacing.
		constexpr double StepFactorPerPass = 0.5;
		double SlideStep = StepFactorPerPass * Lattice.GetPositionStep();
		double HeadingStep = StepFactorPerPass * Lattice.GetHeadingStep();
		const int32 Moves[8][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };

		for (int32 Iteration = 0; Iteration < Params.NumRefineIterations; ++Iteration)
		{
			for (int32 Index = 1; Index < InOutChain.Junctions.Num() - 1 && HasSolveBudget(); ++Index)
			{
				const FJunction& Current = InOutChain.Junctions[Index];
				double BestLength = InOutChain.Words[Index - 1].GetLength() + InOutChain.Words[Index].GetLength();
				bool bFoundBetter = false;
				FJunction BestJunction;
				FArcPath BestBefore;
				FArcPath BestAfter;
				for (const int32* const Move : Moves)
				{
					const double SlideParameter = Current.SlideParameter + Move[0] * SlideStep;
					if (SlideParameter < 0. || SlideParameter > 1.)
					{
						continue;
					}

					FJunction Candidate = Current;
					Candidate.SlideParameter = SlideParameter;
					Candidate.Location = FDirectedLocation2D(FMath::Lerp(Current.SlideStart, Current.SlideEnd, SlideParameter)
						, Current.Location.GetHeadingInRadians() + Move[1] * HeadingStep);

					FArcPath Before;
					if (!SolveWord(InOutChain.Junctions[Index - 1].Location, Candidate.Location, TurnLimits, Stats.NumRefineSolves, Before))
					{
						continue;
					}

					FArcPath After;
					if (!SolveWord(Candidate.Location, InOutChain.Junctions[Index + 1].Location, TurnLimits, Stats.NumRefineSolves, After))
					{
						continue;
					}

					const double Length = Before.GetLength() + After.GetLength();
					if (Length < BestLength - ImprovementEpsilon)
					{
						BestLength = Length;
						BestJunction = Candidate;
						BestBefore = Before;
						BestAfter = After;
						bFoundBetter = true;
					}
				}

				if (bFoundBetter)
				{
					InOutChain.Junctions[Index] = BestJunction;
					InOutChain.Words[Index - 1] = BestBefore;
					InOutChain.Words[Index] = BestAfter;
				}
			}

			SlideStep *= StepFactorPerPass;
			HeadingStep *= StepFactorPerPass;
		}
	}
}

#undef UE_API
