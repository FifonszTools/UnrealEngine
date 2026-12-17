// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "UObject/ObjectMacros.h"
#include "NavDrivablePathTypes.generated.h"

struct FNavDrivablePathPlanStats;

namespace UE::NavDrivablePath
{
	/** Holds the fraction a slope-corrected radius may exceed the base radius by and still count as the base radius. */
	constexpr double NegligibleRadiusGrowth = UE_DOUBLE_KINDA_SMALL_NUMBER;

	/** Holds the slope-corrected radius a free space answers when it cannot answer, as after a failed neighbor query; no chain turns at it. */
	constexpr double UnknownSlopeRadius = TNumericLimits<double>::Max();

	/** Fewest distinct route points a plan needs: a start and a goal. */
	constexpr int32 MinRoutePointCount = 2;

	/** Holds a world-space location and the unit direction at it. */
	struct FDirectedLocation
	{
		FVector Location = FVector::ZeroVector;
		FVector Direction = FVector::ForwardVector;
	};

	/**
	 * The planar state the lattice and the Dubins math run on: world XY and the heading angle atan2(Y, X), with the heading's unit
	 * direction computed once at construction. In world space (Z up) an increasing heading angle is a right turn.
	 */
	struct FDirectedLocation2D
	{
		FVector2D Location = FVector2D::ZeroVector;

		FDirectedLocation2D() = default;
		FDirectedLocation2D(const FVector2D& InLocation, const double InHeadingInRadians)
			: Location(InLocation)
			, HeadingInRadians(InHeadingInRadians)
			, Direction(FMath::Cos(InHeadingInRadians), FMath::Sin(InHeadingInRadians))
		{
		}

		/** InDirection must be the unit direction at InHeadingInRadians; a caller that already has it saves the sine and cosine. */
		FDirectedLocation2D(const FVector2D& InLocation, const double InHeadingInRadians, const FVector2D& InDirection)
			: Location(InLocation)
			, HeadingInRadians(InHeadingInRadians)
			, Direction(InDirection)
		{
			checkSlow(InDirection.Equals(FVector2D(FMath::Cos(InHeadingInRadians), FMath::Sin(InHeadingInRadians)), UE_DOUBLE_KINDA_SMALL_NUMBER));
		}

		/** Drops Z and takes the heading of the horizontal part of the direction; a vertical direction yields heading 0. */
		static FDirectedLocation2D FromDirectedLocation(const FDirectedLocation& In)
		{
			return FDirectedLocation2D(FVector2D(In.Location), FMath::Atan2(In.Direction.Y, In.Direction.X));
		}

		double GetHeadingInRadians() const
		{
			return HeadingInRadians;
		}

		const FVector2D& GetDirection() const
		{
			return Direction;
		}

		/** Returns the state Distance ahead along the heading, with the heading unchanged. */
		FDirectedLocation2D MovedForward(const double Distance) const
		{
			return FDirectedLocation2D(Location + Distance * Direction, HeadingInRadians, Direction);
		}

		/** Headings are compared on the circle, so 0 and 2 pi are equal. */
		bool Equals(const FDirectedLocation2D& Other, const double LocationTolerance, const double HeadingTolerance) const
		{
			return FVector2D::Distance(Location, Other.Location) <= LocationTolerance
				&& FMath::Abs(FMath::FindDeltaAngleRadians(HeadingInRadians, Other.HeadingInRadians)) <= HeadingTolerance;
		}

	private:
		/** Set only together with Direction, by the constructors, so the two cannot fall out of step. */
		double HeadingInRadians = 0.;
		/** Holds cos and sin of HeadingInRadians, so a state's direction costs no trigonometry after construction. */
		FVector2D Direction = FVector2D(1., 0.);
	};

	/** What a probe found along a ray through free space. */
	struct FProbeResult
	{
		/** Free distance from the ray's start, at most the range asked for. */
		double Distance = 0.;
		/** Unit normal of the wall that ended the ray, pointing back toward its start; unset when no single wall did. */
		TOptional<FVector2D> WallNormal;
	};

	/** Holds an impassable edge of the free space in world XY. */
	struct FWall
	{
		FVector2D Start = FVector2D::ZeroVector;
		FVector2D End = FVector2D::ZeroVector;
	};

	/** The three points of a station a caller draws: where it meets the route and where its two probes ended. */
	struct FStationCrossSection
	{
		FVector2D RouteLocation = FVector2D::ZeroVector;
		/** Lies on the driver's left in world space (Z up), Planar::LeftOfHeading of the heading, the side EArcPathPrimitive::TurnLeft turns to. */
		FVector2D Left = FVector2D::ZeroVector;
		FVector2D Right = FVector2D::ZeroVector;
	};

	/** How much a Dubins word may turn, in radians; a word past either bound is skipped as if it left the free space. The defaults bound nothing. */
	struct FWordTurnLimits
	{
		/** Most net heading change: no two headings need more than pi, so a word past this goes the long way round or loops. */
		double MaxNetTurn = TNumericLimits<double>::Max();
		/** Most one arc of the word may sweep: past this it circles, even when its net turn is right. */
		double MaxArcTurn = TNumericLimits<double>::Max();

		/** False for the defaults, so a word search with no limit set skips the check. */
		bool IsBounded() const
		{
			return MaxNetTurn < TNumericLimits<double>::Max() || MaxArcTurn < TNumericLimits<double>::Max();
		}
	};
}

/**
 * Names the attempt of UE::NavDrivablePath::FPlanner::Plan that produced the result, in the order the planner tries them on a corridor;
 * FNavDrivablePathPlanStats::NumRetries says whether that corridor was the route the navigation data returned (0) or a re-searched one.
 */
UENUM()
enum class ENavDrivablePathPlanStage : uint8
{
	None,
	/** FCornerArcPlanner on its own free space (bCornerArcFirstAttempt). */
	CornerArcs,
	/** Names the sparse station lattice (bSparseFirstAttempt) on the band (bBandFirstAttempt). */
	SparseLatticeOnBand,
	/** Names the station lattice at the dense settings on the band. */
	LatticeOnBand,
	/** Names the sparse station lattice on the free space's polygons. */
	SparseLatticeOnPolygons,
	/** Names the station lattice at the dense settings on the polygons, the last attempt on a corridor. */
	LatticeOnPolygons,
};

namespace UE::NavDrivablePath
{
	inline bool IsLatticeStage(const ENavDrivablePathPlanStage Stage)
	{
		return Stage != ENavDrivablePathPlanStage::None && Stage != ENavDrivablePathPlanStage::CornerArcs;
	}

	inline bool IsBandStage(const ENavDrivablePathPlanStage Stage)
	{
		return Stage == ENavDrivablePathPlanStage::SparseLatticeOnBand || Stage == ENavDrivablePathPlanStage::LatticeOnBand;
	}

	inline bool IsSparseLatticeStage(const ENavDrivablePathPlanStage Stage)
	{
		return Stage == ENavDrivablePathPlanStage::SparseLatticeOnBand || Stage == ENavDrivablePathPlanStage::SparseLatticeOnPolygons;
	}
}

/** Returns the enumerator name alone, as in "LatticeOnBand". */
NAVDRIVABLEPATH_API FString LexToString(ENavDrivablePathPlanStage Stage);

/** Inputs of one drivable path plan. Distances are world units, or MinTurnRadius multiples when the name ends in InRadii; angles are degrees. */
USTRUCT(BlueprintType)
struct FNavDrivablePathPlanParams
{
	GENERATED_BODY()

	/**
	 * Smallest turning radius the agent can drive; a plan with a non-positive value fails. Every arc keeps at least this radius on the
	 * surface; only a CornerArcMinRadiusFraction below 1 lets the corner-arc attempt shrink a corner's arc to that fraction of it.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "1.0"))
	float MinTurnRadius = 400.f;

	/**
	 * Corridors searched again with a portal of the failed one excluded, after the first route admits no path. A portal that leaves no
	 * corridor is replaced by the portal ranked next, without spending a retry.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0"))
	int32 MaxRetries = 3;

	/**
	 * Dubins solves one lattice attempt may spend, search and post-passes together. The chain's re-solves and the junction being
	 * refined run unchecked, so an attempt overshoots by that much.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "1"))
	int32 MaxSolves = 20000;

	/**
	 * Dubins solves one Plan call may spend over all of its attempts and corridors; 0 sets no limit. Each lattice attempt gets at most what
	 * the earlier ones left, which it overshoots as it does MaxSolves, by its chain's re-solves and the junction being refined. Once they spent
	 * it no further attempt or corridor search runs: the plan fails, and BlockedLocation is the last place an attempt named, or unset. The corner arcs' word
	 * searches count toward it but are not capped.
	 * An attempt short of solves may still plan, with its smoothing passes cut short. A capped attempt's search hands the turn back from a
	 * leading emptied front sooner, so it may find another chain than an uncapped one even when it does not spend its cap.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0"))
	int32 MaxPlanSolves = 0;

	/**
	 * Wall time one Plan call may take, in milliseconds, from its start (free-space builds included); 0 sets no limit. Past it the call stops as it
	 * does once MaxPlanSolves is spent: the lattice looks at the clock every PlanTimeCheckSolves solves and ends its search at once, an attempt it
	 * ended names no place, and no further attempt or corridor search runs. A solve's cost can rise inside a call, which a solve budget alone does
	 * not bound. Some work is not stopped, so a call can run past it by about one of these: the corner arcs, the corridor searches of a retry
	 * already begun and the build of the next free space; a search's drain of its lists once it spent MaxSolves, which solves nothing and so never
	 * looks at the clock; a found chain's rebuild, a solve per word; and its loop check (MaxChainExtraTurnInDegrees). A found chain's shortcut and refinement passes run but solve no more once
	 * the time is spent, keeping the words they have. Not before the call spent PlanTimeMinSolves: a hitch before the first solves never ends a call.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float MaxPlanMilliseconds = 0.f;

	/** Solves a Plan call spends, over all its attempts, before MaxPlanMilliseconds may stop it, so every call gets a first try however slow its builds. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0"))
	int32 PlanTimeMinSolves = 0;

	/** Lattice solves between two looks at the clock against MaxPlanMilliseconds. */
	static constexpr int32 PlanTimeCheckSolves = 16;

	/**
	 * Polygons within this many radii of the route form the free space; wider than the probe range, since a word bulges past the probed
	 * cross-section.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float FreeSpaceRangeInRadii = 3.f;

	/**
	 * Plan on the band first, one loop of walls built from the free space's walls along the route (FBandFreeSpace). The polygons
	 * follow when the band finds no chain on a corridor, when its chain leaves them, or when it cannot be built. Off, every attempt
	 * plans on the polygons.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path")
	bool bBandFirstAttempt = true;

	/**
	 * Plan with the corner arcs first (FCornerArcPlanner), on the polygons within CornerArcFreeSpaceRangeInRadii of the route; the
	 * lattice plans the corridor when no chain fits. Off, every corridor goes to the lattice.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Corner Arcs")
	bool bCornerArcFirstAttempt = true;

	/**
	 * Polygons within this many radii of the route form the corner-arc attempt's free space; the circles reach one radius from the
	 * route, so the rest is room for the tangents. At or above FreeSpaceRangeInRadii the attempt runs on the lattice's free space instead.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Corner Arcs", meta = (ClampMin = "0.1"))
	float CornerArcFreeSpaceRangeInRadii = 1.5f;

	/**
	 * Smallest circle a corner may shrink to when its arc leaves the free space, as a fraction of MinTurnRadius; at 1 nothing shrinks.
	 * A value under LowestCornerArcMinRadiusFraction is read as that (GetCornerArcMinRadiusFraction).
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Corner Arcs", meta = (ClampMin = "0.5", ClampMax = "1.0"))
	float CornerArcMinRadiusFraction = 1.f;

	/** Holds the floor of CornerArcMinRadiusFraction; the ClampMin above repeats it for the editor, which cannot read a constant. */
	static constexpr float LowestCornerArcMinRadiusFraction = 0.5f;

	/** Arc length between stations along the route, in radii. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.05"))
	float StationSpacingInRadii = 0.75f;

	/** Spaced stations one route may get; a longer route spaces them farther apart to stay within it. Corner stations come on top. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "1"))
	int32 MaxStations = 512;

	/** A route vertex also gets a station, and the corner check, when the route turns by at least this much there. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.0", ClampMax = "180.0"))
	float CornerAngleInDegrees = 15.f;

	/** Positions sampled across each station, spread evenly between its walls. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "1"))
	int32 PositionsPerStation = 5;

	/** Headings sampled at each position, spread around the route direction at the station. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "1"))
	int32 HeadingsPerStation = 5;

	/** Total angular range of the sampled headings, centered on the route direction. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.0", ClampMax = "359.0"))
	float HeadingSpreadInDegrees = 144.f;

	/** How far a station looks for a wall on each side, in radii. A plan fails at once when this reaches FreeSpaceRangeInRadii. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.1"))
	float ProbeRangeInRadii = 2.f;

	/** The outermost positions of a station stay this many radii from its walls; a value below 0 is read as 0. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.0"))
	float WallMarginInRadii = 0.05f;

	/** At each wall position, one more heading parallel to that wall pointing along the route. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice")
	bool bWallHeadings = true;

	/**
	 * Positions sampled across each station the start has an edge to, when more than PositionsPerStation; 0 (the default) samples them as any other.
	 * Near the start only a junction close to the start's own line is reachable with a word that turns less than a circle, and a station's few positions
	 * may leave none there: the search then steps through a loop its passes may not cut out (FNavDrivablePathPlanStats::NumWordLoopChains).
	 * The count is absolute: the sparse attempt (GetSparseParams) keeps it as it is, so a caller with a sparse lattice sets it for the attempt it runs.
	 * It is rounded up to the next k (N - 1) + 1 for N positions per station (to the next odd count for N = 1), so the station keeps every position
	 * it samples otherwise, the middle one of an odd N included; 2N - 1 adds one between each two.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0"))
	int32 StartStationPositions = 0;

	/** Stations within this arc length ahead, in radii, are edge targets. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0.0"))
	float EdgeReachInRadii = 1.5f;

	/** Hard cap on stations ahead a word may reach. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "1"))
	int32 MaxStationsAhead = 4;

	/**
	 * Multiplier on the lower bound to the far end in the lattice search's ordering. 1 finds the shortest chain over the lattice; a
	 * larger value expands fewer junctions and may return a longer chain. A value below 1 is read as 1.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "1.0"))
	float HeuristicScale = 3.f;

	/**
	 * Forward-front solves in one lattice attempt after which the two fronts take turns; until then only the forward front advances,
	 * once the backward front's opening run over the goal's edges is done. 0 takes turns from the first solve after that run.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0"))
	int32 ForwardSolvesBeforeFrontsTakeTurns = 1000;

	/**
	 * Plan on the sparse lattice below first and fall back to the dense settings when it finds no chain. Ignored unless the sparse
	 * lattice is coarser than the dense one in some setting and denser in none (HasSparseLattice).
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Sparse Lattice")
	bool bSparseFirstAttempt = true;

	/** PositionsPerStation of the sparse attempt. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Sparse Lattice", meta = (ClampMin = "1"))
	int32 SparsePositionsPerStation = 3;

	/** HeadingsPerStation of the sparse attempt; an odd count keeps the route direction among the samples. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Sparse Lattice", meta = (ClampMin = "1"))
	int32 SparseHeadingsPerStation = 3;

	/** StationSpacingInRadii of the sparse attempt. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Sparse Lattice", meta = (ClampMin = "0.05"))
	float SparseStationSpacingInRadii = 1.5f;

	/** Replace runs of words by one shorter word that the free space accepts. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice")
	bool bEnableShortcutPass = true;

	/** Coordinate-descent passes over the junctions after the search; 0 disables refinement. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path|Lattice", meta = (ClampMin = "0"))
	int32 NumRefineIterations = 3;

	/** Distance a primitive may leave a polygon by and still count as inside. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float ContainmentTolerance = 1.f;

	/**
	 * Chord tolerance a path type passes to FArcPath::Tessellate when it turns the arcs into path points; the planner does not read it.
	 * A chord lies up to this far from its arc, toward the arc's center; one that would leave the free space is split down to
	 * ContainmentTolerance, so a path point leaves the polygons the plan used by at most about two of those: into the erosion past the
	 * navmesh edge, or into a polygon the query filter excludes.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.1"))
	float TessellationTolerance = 5.f;

	/** Repeats the ClampMin of TessellationTolerance, so FArcNavMeshPath::PlanArcPath holds a C++ caller to it as well. */
	static constexpr float MinTessellationToleranceUU = 0.1f;

	/** Logs a warning when a plan takes longer than this; the plan still completes. Spending the solve budget takes longer than the default. */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float PlanTimeWarningSeconds = 0.005f;

	/**
	 * Most a lattice or corner-arc word may turn its heading by, net, in degrees; 0 turns the check off, and below 180 it rejects words that turn
	 * the short way. No two headings need more than 180, so a word past this goes the long way round or loops. The lattice's search may still
	 * step through one, its shortcut and refinement passes skip them, and a chain left holding one fails the attempt; the corner arcs try another
	 * circle. Such a word can turn 285 degrees one way into a join that needs 75 the other. Off by default: a dead end's turnaround and the
	 * corner arcs' tight joins can need such words; a caller that wants no loops at its minimum radius may set about 225.
	 * By design the chain fails even when a longer word within both word limits fits between the same two junctions, such as a
	 * direct start-to-goal chain's: such a word turned more in total than the loop it would replace in every pair of ends sampled, so a caller
	 * that wants a path there moves its goal instead.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float MaxWordNetTurnInDegrees = 0.f;

	/**
	 * Most one arc of a lattice or corner-arc word may sweep, in degrees; 0 turns the check off. An arc past this circles even when the word's
	 * net turn is right, such as an RLR of 166, 330 and 89 degrees for a 75 degree turn. The arcs are not summed: a word round an obstacle's end
	 * turns one way and back by more than this in all, and a narrow U-turn's middle arc sweeps about 263. The corner arcs' start and goal
	 * circles, one arc each, keep to the lesser of this and MaxWordNetTurnInDegrees. Off by default; about 270 keeps the narrow U-turn.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float MaxWordArcTurnInDegrees = 0.f;

	/**
	 * Most a whole planned path may turn past the least turn its route and its start and goal headings need, in degrees; 0 turns the check
	 * off. The heading is measured against the route's own corners (FArcPath::GetTurnAlongRoute), so a route round a block needs its 360
	 * degrees; on a route without corners the measure is FArcPath::GetExtraTurn. The word limits judge each word alone, so a loop split
	 * across words, or a figure-eight whose arcs cancel inside one word, passes them; a chain past this fails its lattice or corner-arc
	 * attempt, and the next attempt plans. A figure-eight that turns 248 degrees one way, then 266 the other, where its ends need 36, turns
	 * 213 extra; a wide entry turn a car drives well turns about 135 extra. With the check on, a chain whose heading span reaches a full turn
	 * fails too, at any setting, as a circle split evenly about the route's heading stays within the extra turn. Off by default: a dead
	 * end's turnaround, which some callers plan on purpose, can circle; about 180 rejects full circles and keeps every turn a car needs.
	 * The check judges turning, not where the path goes: a path whose heading spans more than 180 can cross its own track and pass, such as a
	 * 200 degree turn between two long straights (40 extra). A car can drive such a path, and the free-space checks still apply to it.
	 */
	UPROPERTY(EditAnywhere, Category = "Drivable Path", meta = (ClampMin = "0.0"))
	float MaxChainExtraTurnInDegrees = 0.f;

	/**
	 * True when MaxChainExtraTurnInDegrees is set and a path's extra turn is past it or its heading span reaches a full turn; both in radians,
	 * as FArcPath::GetTurnAlongRoute measures them (on a route without corners, FArcPath::GetExtraTurn and FArcPath::GetHeadingSpan).
	 * A span rounding leaves just under a full turn still reaches it.
	 */
	bool IsLoopChain(const double ExtraTurnInRadians, const double HeadingSpanInRadians) const
	{
		return MaxChainExtraTurnInDegrees > 0.f
			&& (ExtraTurnInRadians > FMath::DegreesToRadians(static_cast<double>(MaxChainExtraTurnInDegrees))
				|| HeadingSpanInRadians >= UE_DOUBLE_TWO_PI - UE_DOUBLE_SMALL_NUMBER);
	}

	double GetFreeSpaceRange() const
	{
		return FreeSpaceRangeInRadii * MinTurnRadius;
	}

	double GetCornerArcFreeSpaceRange() const
	{
		return CornerArcFreeSpaceRangeInRadii * MinTurnRadius;
	}

	/** CornerArcMinRadiusFraction, at least LowestCornerArcMinRadiusFraction. */
	float GetCornerArcMinRadiusFraction() const
	{
		return FMath::Max(LowestCornerArcMinRadiusFraction, CornerArcMinRadiusFraction);
	}

	/** MaxWordNetTurnInDegrees and MaxWordArcTurnInDegrees in radians, a non-positive setting bounding nothing. */
	UE::NavDrivablePath::FWordTurnLimits GetWordTurnLimits() const
	{
		UE::NavDrivablePath::FWordTurnLimits Limits;
		if (MaxWordNetTurnInDegrees > 0.f)
		{
			Limits.MaxNetTurn = FMath::DegreesToRadians(static_cast<double>(MaxWordNetTurnInDegrees));
		}

		if (MaxWordArcTurnInDegrees > 0.f)
		{
			Limits.MaxArcTurn = FMath::DegreesToRadians(static_cast<double>(MaxWordArcTurnInDegrees));
		}

		return Limits;
	}

	/** True when bCornerArcFirstAttempt asks for a free space of its own, narrower than the lattice's. */
	bool HasCornerArcFreeSpace() const
	{
		return bCornerArcFirstAttempt && CornerArcFreeSpaceRangeInRadii < FreeSpaceRangeInRadii;
	}

	/** Bucket size of the free space's box grid: a word's box is about one radius across. */
	double GetFreeSpaceBucketSize() const
	{
		return MinTurnRadius;
	}

	/** Solves a lattice attempt may spend after the call's earlier attempts spent SpentSolves: MaxSolves, or what MaxPlanSolves leaves when that is less. */
	int32 GetAttemptMaxSolves(const int32 SpentSolves) const
	{
		return MaxPlanSolves > 0 ? FMath::Clamp(MaxPlanSolves - SpentSolves, 0, MaxSolves) : MaxSolves;
	}

	/** True when MaxPlanSolves is set and SpentSolves reached it. */
	bool IsPlanSolveBudgetSpent(const int32 SpentSolves) const
	{
		return MaxPlanSolves > 0 && SpentSolves >= MaxPlanSolves;
	}

	/**
	 * True once the call's time is spent (FNavDrivablePathPlanStats::bPlanTimeSpent, from MaxPlanMilliseconds): looks at the clock, and latches
	 * the stats, only once the call spent CallSolves of at least PlanTimeMinSolves.
	 */
	bool IsPlanTimeSpent(FNavDrivablePathPlanStats& InOutStats, const int32 CallSolves) const;

	/** True when bSparseFirstAttempt asks for a sparse lattice that is coarser than the dense one in some setting and denser in none. */
	bool HasSparseLattice() const
	{
		const bool bCoarser = SparsePositionsPerStation < PositionsPerStation || SparseHeadingsPerStation < HeadingsPerStation
			|| SparseStationSpacingInRadii > StationSpacingInRadii;
		const bool bDenser = SparsePositionsPerStation > PositionsPerStation || SparseHeadingsPerStation > HeadingsPerStation
			|| SparseStationSpacingInRadii < StationSpacingInRadii;
		return bSparseFirstAttempt && bCoarser && !bDenser;
	}

	/** These settings with the sparse lattice in place of the dense one and no sparse attempt of its own. */
	FNavDrivablePathPlanParams GetSparseParams() const
	{
		FNavDrivablePathPlanParams Sparse = *this;
		Sparse.PositionsPerStation = SparsePositionsPerStation;
		Sparse.HeadingsPerStation = SparseHeadingsPerStation;
		Sparse.StationSpacingInRadii = SparseStationSpacingInRadii;
		Sparse.bSparseFirstAttempt = false;
		return Sparse;
	}
};

/**
 * Counters of one plan. A solve is one Dubins word search inside the free space, counted again when re-solved at a slope-corrected radius.
 * The counters ResetAttemptCounters zeroes describe the attempt that produced the result, the last one on failure; the rest cover the plan.
 */
USTRUCT(BlueprintType)
struct FNavDrivablePathPlanStats
{
	GENERATED_BODY()

	/** Names the attempt that found the chain; None when none did. A plan rejected on the navmesh afterward keeps the attempt's stage. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	ENavDrivablePathPlanStage Stage = ENavDrivablePathPlanStage::None;

	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumStations = 0;

	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumFreeSpacePolys = 0;

	/**
	 * Walls of the band built for the corridor of the result, the last corridor on failure; 0 with bBandFirstAttempt off or a band
	 * that did not build.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumBandWalls = 0;

	/** Junctions the lattice search closed and expanded, on both of its fronts; the start and the goal count once each. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumExpansions = 0;

	/**
	 * Solves of the lattice search. After the corner arcs (Stage CornerArcs) no lattice ran, so the lattice counters are zero and this
	 * counts their Dubins word searches between circles with no common tangent (FCornerArcPlanner::FStats::NumSolves), found or not.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumSolves = 0;

	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumShortcutSolves = 0;

	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumRefineSolves = 0;

	/** Junctions sampled for the search, start and goal included. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumJunctions = 0;

	/** Dubins word sets the search built, one per front and edge popped at its bound; the lower bounds' per-junction sets are not counted. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumEdgeWordSets = 0;

	/**
	 * Open-list pops of the lattice search, both fronts. An entry pops up to three times, at its bound, its shortest word and
	 * its fitting word, before its junction closes, the entry records the meeting of the two fronts, or it is dropped.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumOpenListPops = 0;

	/** Corridors found by a search after the first route failed, planned or not. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumRetries = 0;

	/** Routes the corner check rejected before any solve, once per corridor when the band and the polygons both reject it. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumCornerRejections = 0;

	/** Wall time of the Plan call: the free-space and band builds, every attempt and every retry. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 PlanTimeMicroseconds = 0;

	/** Length of the planned arc path in world units; 0 when the plan failed. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	float PathLength = 0.f;

	/** Chains a band attempt found that the polygons rejected, over every corridor; the polygons then plan the corridor. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumRejectedBandChains = 0;

	/** Chains a lattice or corner-arc attempt found that turned past MaxChainExtraTurnInDegrees, over every corridor; the next attempt then plans. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumLoopChains = 0;

	/**
	 * Chains a lattice search found whose words still turned past MaxWordNetTurnInDegrees or MaxWordArcTurnInDegrees after the shortcut and
	 * refinement passes, over every attempt; each fails its attempt, naming how far the search got (TStationLatticePlanner::GetReachedLocation).
	 */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumWordLoopChains = 0;

	/** Sparse lattice attempts over every free space and corridor. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumSparseAttempts = 0;

	/** Corridors the planner built or started a free space for, or tried to, the corner arcs' on-demand one included; 0 when it refused its input. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumCorridorFreeSpaceBuilds = 0;

	/**
	 * Solves of every attempt that found no chain, over free spaces, lattices and corridors, the last attempt included when the plan
	 * failed; a planned result adds NumAttemptSolves() to make the plan's total.
	 */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	int32 NumFailedAttemptSolves = 0;

	/** Set once the call ran past FNavDrivablePathPlanParams::MaxPlanMilliseconds: its attempts stopped as they do with MaxPlanSolves spent. */
	UPROPERTY(VisibleAnywhere, Category = "Drivable Path")
	bool bPlanTimeSpent = false;

	/**
	 * FPlatformTime::Seconds() at which the call's MaxPlanMilliseconds runs out, 0 with no limit: FPlanner::Plan sets it, as a caller of a
	 * lattice planner of its own may.
	 */
	double PlanDeadlineSeconds = 0.;

	/**
	 * True once the clock reaches PlanDeadlineSeconds. The first such call sets bPlanTimeSpent, and every later call then returns true
	 * without looking at the clock, even with the deadline cleared. No deadline (0) never passes, unless an earlier call already latched.
	 */
	bool IsPastPlanDeadline()
	{
		if (!bPlanTimeSpent && PlanDeadlineSeconds > 0. && FPlatformTime::Seconds() >= PlanDeadlineSeconds)
		{
			bPlanTimeSpent = true;
		}

		return bPlanTimeSpent;
	}

	/** Search, shortcut and refinement solves of the attempt the counters describe. */
	int32 NumAttemptSolves() const
	{
		return NumSolves + NumShortcutSolves + NumRefineSolves;
	}

	/** Returns the solves of the whole plan: NumFailedAttemptSolves, plus NumAttemptSolves() when an attempt found the chain. */
	int32 NumPlanSolves() const
	{
		return NumFailedAttemptSolves + (Stage != ENavDrivablePathPlanStage::None ? NumAttemptSolves() : 0);
	}

	void ResetAttemptCounters()
	{
		PathLength = 0.f;
		NumStations = 0;
		NumFreeSpacePolys = 0;
		NumBandWalls = 0;
		NumExpansions = 0;
		NumSolves = 0;
		NumShortcutSolves = 0;
		NumRefineSolves = 0;
		NumJunctions = 0;
		NumEdgeWordSets = 0;
		NumOpenListPops = 0;
	}
};

inline bool FNavDrivablePathPlanParams::IsPlanTimeSpent(FNavDrivablePathPlanStats& InOutStats, const int32 CallSolves) const
{
	return InOutStats.bPlanTimeSpent || (CallSolves >= PlanTimeMinSolves && InOutStats.IsPastPlanDeadline());
}
