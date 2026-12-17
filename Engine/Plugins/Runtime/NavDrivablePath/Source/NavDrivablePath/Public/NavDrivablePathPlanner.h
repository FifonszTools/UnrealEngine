// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AI/Navigation/NavigationTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathTypes.h"

#define UE_API NAVDRIVABLEPATH_API

class ARecastNavMesh;
struct FNavigationPortalEdge;
struct FNavMeshPath;

namespace UE::NavDrivablePath
{
	struct FPolygonFreeSpace;
	struct FPolygonSource;

	/** What one plan produced. */
	struct FPlanResult
	{
		FArcPath ArcPath;
		/**
		 * Polygons of the navmesh corridor the path was planned along, in driving order as FNavMeshPath::PathCorridor lists
		 * them, or the seeds of a polygon source; empty for a plan on a prebuilt free space.
		 */
		TArray<NavNodeRef> PathCorridor;
		/**
		 * Holds the polygon refs (FPolygonFreeSpace::GetPolyNodeRefs) of the free space of the attempt that produced the result, in
		 * polygon order; the last attempt's on failure, empty when no free space was built. After the corner arcs on an on-demand free
		 * space (FOnDemandPolygonFreeSpace) these are the polygons it kept, which hold the path.
		 */
		TArray<NavNodeRef> FreeSpacePolys;
		FNavDrivablePathPlanStats Stats;
		/**
		 * Where the last attempt failed: the rejected route corner, or the station the search ran out at. Unset when nothing names a
		 * place: success, a spent solve budget, a route without stations, a corridor without free space, a lattice chain that still looped
		 * after its passes. A spent MaxPlanSolves or plan time keeps the place an earlier attempt of the call named, and so does a chain the
		 * loop check (MaxChainExtraTurnInDegrees) or, found on the band, the polygons rejected.
		 */
		TOptional<FVector2D> BlockedLocation;
		/**
		 * When the last lattice attempt failed naming no place (out of solves or of the call's time, or a chain that still looped after its
		 * passes; an earlier attempt's BlockedLocation may still be set): a junction its search from the start closed at the farthest station
		 * (TStationLatticePlanner::GetReachedLocation). Unset otherwise.
		 */
		TOptional<FDirectedLocation2D> ReachedLocation;
		/**
		 * When the last lattice attempt's chain still looped after its passes (FNavDrivablePathPlanStats::NumWordLoopChains): where its first
		 * word past the turn limits starts (TStationLatticePlanner::GetLoopWordStart), and that word's net turn in radians, positive right (the
		 * heading increases), as Dubins::FWordSet::GetNetTurn counts it. Unset, and 0, otherwise.
		 */
		TOptional<FDirectedLocation2D> LoopWordStart;
		double LoopWordTurn = 0.;
	};

	/** What the last attempt passed through, for drawing. Filled only when a caller asks for it. */
	struct FPlanDebugGeometry
	{
		/** The route the stations were placed along; on a retry, the string-pulled corridor of that retry. */
		TArray<FVector2D> Route;
		TArray<FStationCrossSection> Stations;
		/** Every junction the lattice sampled, start and goal included. */
		TArray<FDirectedLocation2D> SampledJunctions;
		/** Junctions of the final chain in driving order; empty on failure. */
		TArray<FDirectedLocation2D> Junctions;
		/**
		 * Walls of the free space, each kept polygon's edges minus its portal spans; empty unless the band (bBandFirstAttempt) asked for
		 * them, and after the corner arcs on an on-demand free space, which keeps no walls.
		 */
		TArray<FWall> FreeSpaceWalls;
		/** Walls of the band built for the last corridor (bBandFirstAttempt); empty when none was built. */
		TArray<FWall> BandWalls;
		/** Corridors of the attempts that failed, oldest first; the other members describe the last attempt. */
		TArray<TArray<NavNodeRef>> RejectedCorridors;

		/** Empties what describes one attempt; keeps RejectedCorridors. */
		void ResetAttemptGeometry()
		{
			Route.Reset();
			Stations.Reset();
			SampledJunctions.Reset();
			Junctions.Reset();
			FreeSpaceWalls.Reset();
			BandWalls.Reset();
		}
	};

	/**
	 * Plans a drivable path in stages: the corner arcs (bCornerArcFirstAttempt), the station lattice when they fail, then corridors
	 * searched again with a portal of the failed one excluded, the next ranked one when a portal leaves no corridor. Stateless between calls.
	 */
	class FPlanner final
	{
	public:
		/**
		 * Plans along the path's points inside the free space its corridor seeds, honoring its query filter; game thread only. Fails at
		 * once, with Stage None, on a non-positive MinTurnRadius, a FreeSpaceRangeInRadii at or below ProbeRangeInRadii, an empty corridor,
		 * a path that was not string pulled (ERecastPathFlags::SkipStringPulling), or fewer than MinRoutePointCount distinct points.
		 */
		UE_API bool Plan(const ARecastNavMesh& NavMesh
			, const FNavMeshPath& CorridorPath
			, const FDirectedLocation& Start
			, const FDirectedLocation& Goal
			, const FNavDrivablePathPlanParams& Params
			, FPlanResult& OutResult
			, FPlanDebugGeometry* OutDebugGeometry = nullptr) const;

		/**
		 * Plans along InRoute, which needs MinRoutePointCount distinct points, inside a prebuilt free space no other thread queries during
		 * the call. Fails at once, with Stage None, on a non-positive MinTurnRadius or a FreeSpaceRangeInRadii at or below ProbeRangeInRadii;
		 * no retry stage without a navmesh. The band needs the free space's walls (FPolygonFreeSpace(Params) keeps them), and the corner
		 * arcs run on CornerArcFreeSpace when it is given and HasCornerArcFreeSpace() holds, else on FreeSpace.
		 */
		UE_API bool Plan(const FPolygonFreeSpace& FreeSpace
			, TConstArrayView<FVector2D> InRoute
			, const FDirectedLocation& Start
			, const FDirectedLocation& Goal
			, const FNavDrivablePathPlanParams& Params
			, FPlanResult& OutResult
			, FPlanDebugGeometry* OutDebugGeometry = nullptr
			, const FPolygonFreeSpace* CornerArcFreeSpace = nullptr) const;

		/**
		 * Plans one corridor as the navmesh overload does, on the polygons Source names: the lattice's free space is built only when the corner
		 * arcs fail. Rejects what the prebuilt overload rejects and a source without seeds; calls Source on the calling thread, during the call.
		 */
		UE_API bool Plan(const FPolygonSource& Source
			, TConstArrayView<FVector2D> InRoute
			, const FDirectedLocation& Start
			, const FDirectedLocation& Goal
			, const FNavDrivablePathPlanParams& Params
			, FPlanResult& OutResult
			, FPlanDebugGeometry* OutDebugGeometry = nullptr) const;

		/**
		 * Ranks the portals of a corridor for a retry to exclude, OutRankedPortals holding their indices: the nearest to BlockedLocation
		 * first, or the narrowest first when it is unset; equals keep their corridor order. Empty for no portals.
		 */
		static UE_API void RankPortalsToExclude(TConstArrayView<FNavigationPortalEdge> Portals
			, const TOptional<FVector2D>& BlockedLocation
			, TArray<int32>& OutRankedPortals);

		/** Caps the ranked portals one retry tries in turn before it gives up. */
		static constexpr int32 MaxPortalCandidatesPerRetry = 3;
	};
}

#undef UE_API
