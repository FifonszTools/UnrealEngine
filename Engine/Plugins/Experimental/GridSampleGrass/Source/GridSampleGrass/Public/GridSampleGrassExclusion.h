// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Math/Box.h"
#include "Math/Box2D.h"
#include "Math/NumericLimits.h"
#include "Math/Vector2D.h"
#include "Math/Transform.h"
#include "Misc/Guid.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class AActor;
class UMeshComponent;
class UWorld;
class UStaticMesh;
class UObject;

namespace GridSampleGrassExclusion
{
	/** Top-down outline of a mesh with an exclusion component. Gathered once per world and shared by its grass fields. */
	struct FFootprint
	{
		TArray<FVector2f> PolygonCm;
		FBox2f BoundsCm = FBox2f(ForceInit);
		/** Move the grass edge outward, or inward for negative values. */
		float EdgeOffsetCm = 0.0f;
		/** Lowest world Z of the mesh points the outline was built from. */
		float MinZCm = 0.0f;
		/** Maximum gap above ground that still clears grass. Max float disables the ground check. */
		float MaxGroundGapCm = TNumericLimits<float>::Max();
		/** Gap above ground where the cut starts as a point, growing to full size at MaxGroundGapCm. Values not above MaxGroundGapCm keep the hard switch. */
		float FadeStartGapCm = 0.0f;
	};

	/** Footprints of actors and other exclusion sources in one world, kept between updates. */
	using FFootprintsBySource = TMap<TWeakObjectPtr<const UObject>, TArray<FFootprint>>;

	/** Shared padding, collision and ground rules for actor and entity meshes. */
	struct FSettings
	{
		float EdgeOffsetCm = 0.0f;
		float MaxGroundGapCm = TNumericLimits<float>::Max();
		float FadeStartGapCm = 0.0f;
		bool bTightFootprint = true;
		/** A closed outline needs at least this many points. */
		static constexpr int32 MinOutlinePoints = 3;
		/** Custom closed outline in world space. When set it replaces the mesh footprints. */
		TArray<FVector> OutlineCm;

		/** Place a local outline in the world, at the lowest point of the meshes it stands for when known. Too few points leave the mesh footprints in use. */
		void SetOutline(TConstArrayView<FVector2D> LocalPoints, const FTransform& Frame, TOptional<double> BottomZCm = {})
		{
			OutlineCm.Reset();
			if (LocalPoints.Num() >= MinOutlinePoints)
			{
				OutlineCm.Reserve(LocalPoints.Num());
				for (const FVector2D& Point : LocalPoints)
				{
					FVector WorldPoint = Frame.TransformPosition(FVector(Point, 0.0));
					WorldPoint.Z = BottomZCm.Get(WorldPoint.Z);
					OutlineCm.Add(WorldPoint);
				}
			}
		}

		bool operator==(const FSettings&) const = default;
	};

	/** One mesh in world space. Missing simple collision falls back to its local bounds. */
	struct FMeshInstance
	{
		FMeshInstance() = default;
		GRIDSAMPLEGRASS_API FMeshInstance(UStaticMesh* Mesh, const FBox& Bounds, const FTransform& WorldTransform);

		TWeakObjectPtr<UStaticMesh> StaticMesh;
		FBox LocalBounds = FBox(ForceInit);
		FTransform Transform = FTransform::Identity;
		/** Collision edits can leave the mesh and its render bounds unchanged. */
		FGuid CollisionGuid;

		bool Equals(const FMeshInstance& Other, double TransformTolerance) const
		{
			return StaticMesh == Other.StaticMesh && CollisionGuid == Other.CollisionGuid && LocalBounds == Other.LocalBounds && Transform.Equals(Other.Transform, TransformTolerance);
		}

		bool operator==(const FMeshInstance& Other) const
		{
			return Equals(Other, UE_DOUBLE_SMALL_NUMBER);
		}
	};

	/** Frames between updates for an update rate enum, zero for the default of one update every 0.25 seconds. */
	template <typename RateType>
	int32 GetUpdateFrameInterval(RateType Rate)
	{
		return Rate == RateType::EveryFrame ? 1 : (Rate == RateType::EverySecondFrame ? 2 : 0);
	}

	/** Update a non-actor source on the game thread. Unchanged meshes do not rebuild coverage. A moved source updates the grass once every UpdateFrameInterval frames, zero keeps the default of one update every 0.25 seconds. */
	GRIDSAMPLEGRASS_API void SetMeshSource(const UObject* Source, const FSettings& Settings, const TArray<FMeshInstance>& Meshes, int32 UpdateFrameInterval = 0);
	GRIDSAMPLEGRASS_API void RemoveMeshSource(const UObject* Source);

	/** Trace the real outline of some meshes seen from above, in the XY plane of OutlineSpace. Of separate pieces only the largest is returned. */
	GRIDSAMPLEGRASS_API bool TraceMeshOutline(TConstArrayView<FMeshInstance> Meshes, const FTransform& OutlineSpace, TArray<FVector2D>& OutPoints);
	/** The same trace, but with one outline for each separate piece of the meshes, largest first. Only the eight largest pieces are returned. False when there is nothing to trace. */
	GRIDSAMPLEGRASS_API bool TraceMeshOutlines(TConstArrayView<FMeshInstance> Meshes, const FTransform& OutlineSpace, TArray<TArray<FVector2D>>& OutParts);

	/** The one rule for which meshes give grass and exclusions their shape, for actor and entity meshes alike. Hidden helpers such as collision boxes do not count, the shape follows what can be seen in game. */
	inline bool CountsTowardShape(bool bInWorld, bool bVisibleInGame, bool bEditorOnly)
	{
		return bInWorld && bVisibleInGame && !bEditorOnly;
	}

	/** True for an actor mesh that shapes an exclusion, see CountsTowardShape. */
	GRIDSAMPLEGRASS_API bool IsFootprintMesh(const UMeshComponent* Mesh);

	/** Coverage edge width in cells. CPU and shader checks must use the same width. */
	inline constexpr float CoverageRangeCells = 2.0f;
	/** Maximum vertices uploaded per coverage window. Each spline is sampled to fit it alone, and shapes past the shared budget are skipped with a once-per-field warning. */
	inline constexpr int32 MaxCoverageVertices = 8192;
	inline constexpr int32 MaxCoverageShapes = 256;
	/** Leave room for exclusions when deciding whether separate presets can share coverage. */
	inline constexpr int32 ReservedExclusionShapes = MaxCoverageShapes / 4;
	inline constexpr int32 ReservedExclusionVertices = MaxCoverageVertices / 4;

	/** GPU layout of one exclusion shape, matches FGridSampleGrassExclusionShape in GridSampleGrassGridmap.usf. */
	struct FPackedShape
	{
		FVector2f BoundsMinCm = FVector2f::ZeroVector;
		FVector2f BoundsMaxCm = FVector2f::ZeroVector;
		uint32 VertexOffset = 0;
		uint32 VertexCount = 0;
		uint32 EdgeBlockOffset = 0;
		float EdgeOffsetCm = 0.0f;

		bool operator==(const FPackedShape&) const = default;
	};

	/** Exclusion shapes of one field as sent to its proxy. */
	struct FPackedShapes
	{
		TArray<FPackedShape> Shapes;
		TArray<FVector2f> VerticesCm;

		void Add(TConstArrayView<FVector2f> PolygonCm, const FBox2f& BoundsCm, float EdgeOffsetCm = 0.0f)
		{
			FPackedShape& Shape = Shapes.AddDefaulted_GetRef();
			Shape.BoundsMinCm = BoundsCm.Min;
			Shape.BoundsMaxCm = BoundsCm.Max;
			Shape.EdgeOffsetCm = EdgeOffsetCm;
			Shape.VertexOffset = (uint32)VerticesCm.Num();
			Shape.VertexCount = (uint32)PolygonCm.Num();
			VerticesCm.Append(PolygonCm.GetData(), PolygonCm.Num());
		}

		/** The point of a shape's outline nearest to PointCm, or PointCm itself when it lies inside. */
		FVector2f GetClosestPointCm(int32 ShapeIndex, const FVector2f& PointCm) const
		{
			const FPackedShape& Shape = Shapes[ShapeIndex];
			bool bInside = false;
			float NearestDistanceSqr = TNumericLimits<float>::Max();
			FVector2f NearestCm = FBox2f(Shape.BoundsMinCm, Shape.BoundsMaxCm).GetClosestPointTo(PointCm);
			for (uint32 Index = 0, Previous = Shape.VertexCount - 1; Index < Shape.VertexCount; Previous = Index++)
			{
				const FVector2f& A = VerticesCm[Shape.VertexOffset + Previous];
				const FVector2f& B = VerticesCm[Shape.VertexOffset + Index];
				if ((A.Y > PointCm.Y) != (B.Y > PointCm.Y) && PointCm.X < A.X + (PointCm.Y - A.Y) * (B.X - A.X) / (B.Y - A.Y))
				{
					bInside = !bInside;
				}
				const FVector2f OnEdgeCm = FMath::ClosestPointOnSegment2D(PointCm, A, B);
				const float DistanceSqr = FVector2f::DistSquared(OnEdgeCm, PointCm);
				if (DistanceSqr < NearestDistanceSqr)
				{
					NearestDistanceSqr = DistanceSqr;
					NearestCm = OnEdgeCm;
				}
			}
			return bInside ? PointCm : NearestCm;
		}

		bool operator==(const FPackedShapes&) const = default;
	};

	/** Queue a rebuild of every footprint in one world at end of frame. Use after mesh or collision asset edits, undo and Blueprint recompiles. */
	GRIDSAMPLEGRASS_API void RequestRebuild(const UWorld* World);

	/** Queue an update of one actor's footprints from any thread. Updates are rate limited per world, but the final state is always applied. UpdateFrameInterval works as in SetMeshSource. */
	GRIDSAMPLEGRASS_API void RequestActorRebuild(const AActor* Actor, int32 UpdateFrameInterval = 0);

	/** Queue a field refresh from any thread for field moves. Updates are rate limited, but the final position is always applied. UpdateFrameInterval works as in SetMeshSource. */
	GRIDSAMPLEGRASS_API void RequestMovementRebuild(const UWorld* World, int32 UpdateFrameInterval = 0);

	/** Count the actors that own exclusion components, which keeps instance changes watched only while any exist. */
	void AddExclusionOwner(const AActor* Owner);
	void RemoveExclusionOwner(const AActor* Owner);

	/** Rebuild the footprints of the given actors, or of every registered exclusion when bAll is set or nothing is cached yet. */
	GRIDSAMPLEGRASS_API const FFootprintsBySource& UpdateFootprints(const UWorld* World, bool bAll, TConstArrayView<TWeakObjectPtr<const AActor>> Actors, TSet<TWeakObjectPtr<UStaticMesh>>* InOutStaticMeshes = nullptr);

	/** Drop the footprints kept for a world, or for every world when World is null. The next update rebuilds them all. */
	GRIDSAMPLEGRASS_API void ForgetWorld(const UWorld* World);
}

/** The plane a grass actor's blades stand on. Must match FGridSampleGrassChunkPlane in GridSampleGrassCommon.ush. */
struct FGridSampleGrassChunkPlane
{
	FVector2f OriginCm = FVector2f::ZeroVector;
	float OriginZCm = 0.0f;
	/** The actor's index in its field, so a coverage cell can say which actor owns it. */
	uint32 ChunkIndex = 0;
	/** Height change per cm along world X and Y. */
	FVector2f SlopeZ = FVector2f::ZeroVector;
	FVector2f Padding = FVector2f::ZeroVector;

	float GetHeightCm(const FVector2f& PointCm) const
	{
		return OriginZCm + FVector2f::DotProduct(PointCm - OriginCm, SlopeZ);
	}

	bool operator==(const FGridSampleGrassChunkPlane&) const = default;
};

static_assert(sizeof(FGridSampleGrassChunkPlane) == 32, "FGridSampleGrassChunkPlane must match the HLSL struct.");

/** All grass actor outlines of one field and their planes, in the same order. */
struct FGridSampleGrassChunkShapes
{
	/** Cells store the owning actor in 16 bits, and this value means none. */
	static constexpr uint32 NoChunk = 0xffffu;

	GridSampleGrassExclusion::FPackedShapes Outlines;
	TArray<FGridSampleGrassChunkPlane> Planes;
	/** World bounds of all outlines, with Z covering every plane inside its outline. */
	FBox BoundsCm = FBox(ForceInit);

	bool IsEmpty() const
	{
		return Outlines.Shapes.IsEmpty();
	}

	bool operator==(const FGridSampleGrassChunkShapes&) const = default;
};
