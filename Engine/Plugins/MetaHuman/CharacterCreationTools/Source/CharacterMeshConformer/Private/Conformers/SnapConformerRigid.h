// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StaticArray.h"
#include "FrameTypes.h"
#include "Math/IntVector.h"
#include "Math/Vector.h"

namespace UE::CharacterMeshConformer::Private
{
	/** Snaps coincident root vertices to the driver and moves remaining vertices rigidly with their root surface frames. */
	class FSnapRigidBinding
	{
	public:
		struct FBindParams
		{
			/** Conformer vertices at bind time. */
			TConstArrayView<FVector3f> ConformerPositions;

			/** Conformer triangles; empty means every vertex is its own island. */
			TConstArrayView<FIntVector3> ConformerTriangles;

			/** Reference vertices (the face archetype). */
			TConstArrayView<FVector3f> ReferencePositions;

			/** Reference triangles; empty means vertices only translate. */
			TConstArrayView<FIntVector3> ReferenceTriangles;

			/** Per conformer vertex, its coincident reference vertex or INDEX_NONE. */
			TConstArrayView<int32> ReferenceIndexByVertex;
		};

		/** @return false if no vertex is mapped or the arrays do not fit each other. */
		bool Bind(const FBindParams& InParams);

		/**
		 * Conformed positions, one per conformer vertex. InDriverPositions is indexed like the reference; only the vertices of
		 * GetRequiredReferenceVertices() are read.
		 *
		 * @return false if not bound or InDriverPositions has no more than GetMaxReferenceIndex() positions.
		 */
		bool Evaluate(TConstArrayView<FVector3f> InDriverPositions, TArray<FVector3f>& OutPositions) const;

		void Reset();

		bool IsBound() const;
		int32 GetNumVertices() const;
		int32 GetNumIslands() const;

		/** Islands that rotate with frames of the face (the others only translate). */
		int32 GetNumRigidIslands() const;

		/** Islands bound as strips: one frame per root, blended along the mesh. */
		int32 GetNumStripIslands() const;

		/** The island of a conformer vertex. */
		int32 GetIslandOfVertex(int32 InVertexIndex) const;

		/** Root frames: one per card, one per root of a strip. */
		int32 GetNumFrames() const;

		/** The single frame of a card island, INDEX_NONE for a strip. */
		int32 GetFrameOfIsland(int32 InIslandIndex) const;

		/** Every reference vertex Evaluate reads, sorted: the snapped vertices and the root triangles with their neighbors. */
		TConstArrayView<int32> GetRequiredReferenceVertices() const;

		/** The highest index of GetRequiredReferenceVertices(), INDEX_NONE when not bound. */
		int32 GetMaxReferenceIndex() const;

		/** A root frame on the reference (X = tangent, Y = bitangent, Z = normal). False for a root that only translates. */
		bool GetRestFrame(int32 InFrameIndex, UE::Geometry::FFrame3f& OutFrame) const;

		/** A root frame on a driver (X = tangent, Y = bitangent, Z = normal). False for a root that only translates. */
		bool ComputeDrivenFrame(int32 InFrameIndex, TConstArrayView<FVector3f> InDriverPositions, UE::Geometry::FFrame3f& OutFrame) const;

		/** A strip is an island whose roots spread wider than this fraction of the island's reach from their centroid. */
		static constexpr float StripRootSpread = 0.5f;

		/** Roots a strip vertex follows. */
		static constexpr int32 MaxStripInfluences = 3;

	private:
		/** A root frame and the snapped vertices that place it. */
		struct FRoot
		{
			/** Reference triangle of the frame, or INDEX_NONE components for a root that only translates. */
			FIntVector3 RootTriangle = FIntVector3(INDEX_NONE);
			FVector3f RootBarycentrics = FVector3f::ZeroVector;
			UE::Geometry::FFrame3f RestFrame;

			/** Per root triangle corner: range in NormalTriangles of the reference triangles around it. */
			TStaticArray<int32, 3> NormalTriangleStart{ InPlace, 0 };
			TStaticArray<int32, 3> NormalTriangleCount{ InPlace, 0 };

			/** Range in MappedVertices of the snapped vertices of this root. */
			int32 MappedStart = 0;
			int32 MappedCount = 0;

			/** Centroid of the snapped vertices at bind time: world position, and coordinates in RestFrame. */
			FVector3f RestMappedCentroid = FVector3f::ZeroVector;
			FVector3f RestMappedCentroidLocal = FVector3f::ZeroVector;

			/** For a card without snapped vertices: the snapped vertex whose displacement it takes when it only translates. */
			int32 AnchorVertex = INDEX_NONE;

			bool IsRigid() const;
		};

		/** A root a vertex follows: its weight and the vertex's coordinates in the root's rest frame (or its bind-time position). */
		struct FInfluence
		{
			int32 Root = INDEX_NONE;
			float Weight = 0.0f;
			FVector3f Local = FVector3f::ZeroVector;
		};

		/** Normal of reference vertex corner InCorner of a root triangle, from the triangles around it. */
		FVector3f ComputeCornerNormal(const FRoot& InRoot, int32 InCorner, TConstArrayView<FVector3f> InPositions) const;

		bool ComputeFrame(const FRoot& InRoot, TConstArrayView<FVector3f> InPositions, UE::Geometry::FFrame3f& OutFrame) const;

		/** Mean of the driver positions of a root's snapped vertices. */
		FVector3f ComputeDrivenMappedCentroid(const FRoot& InRoot, TConstArrayView<FVector3f> InDriverPositions) const;

		TArray<FVector3f> OriginalPositions;
		TArray<int32> ReferenceIndexByVertex;
		TArray<int32> IslandByVertex;

		/** Per island: its frame for a card, INDEX_NONE for a strip. */
		TArray<int32> FrameByIsland;

		/** Per vertex: its range in Influences (none for snapped vertices). */
		TArray<int32> InfluenceStart;
		TArray<FInfluence> Influences;

		TArray<FRoot> Roots;
		TArray<int32> MappedVertices;
		TArray<FIntVector3> NormalTriangles;
		TArray<int32> RequiredReferenceVertices;

		int32 NumRigidIslands = 0;
		int32 NumStripIslands = 0;
		int32 MaxReferenceIndex = INDEX_NONE;
	};
}
