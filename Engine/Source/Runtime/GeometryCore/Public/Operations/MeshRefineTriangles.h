// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "GeometryTypes.h"
#include "HAL/Platform.h"
#include "IndexTypes.h"
#include "Misc/Optional.h"
#include "Util/FlatHashMap.h"
#include "VectorTypes.h"

namespace UE
{
namespace Geometry
{

/**
 * Refines triangles of a dynamic mesh: replaces each 'parent' triangle with 'child' triangles that subdivide it, carrying all attributes.
 * Note this is a heavier-duty operation relative to pokes/splits, and intended for e.g. inserting arbitrarily complex sub-triangulations,
 * not as a replacement for those simpler operations.
 *
 * Add the new vertices and the child triangles in any order, then call Apply. The mesh isn't touched until Apply.
 *
 * Each child triangle has one parent. Its corners are that parent's corners, or new vertices added inside that parent or on one of its sides.
 * Corners on parent corners keep the parent's overlay elements, so seams along the boundary of the refined triangles don't change.
 *
 * The requirements on the added vertices and triangles are:
 *  - each child's three corners are distinct
 *  - every triangle on an edge with AddVertexOnEdge vertices is a parent
 *  - a child edge along a parent side joins adjacent vertices on that side, in the parent's winding
 *  - no overlapping or repeated children
 *  - every new vertex is used by a child
 *  - every part of each parent is covered by a child
 *  - each parent's children form a single disk, with no closed piece apart from it or pinched onto it
 *  - no vertex ends up over the mesh's valence limit
 * With EChecks::All, Apply rejects input that breaks any requirement, before the mesh is touched.
 * With EChecks::None, breaking requirements can corrupt the mesh.
 *
 * After a successful Apply, vertex IDs are unchanged and pre-existing edge IDs stay valid.
 * GetNewVertexIDs and GetChildTriangleIDs return the IDs of the added vertices and triangles.
 */
class FMeshRefineTriangles
{
public:

	/** How much Apply validates */
	enum class EChecks : uint8
	{
		/**
		 * Reject input that breaks the requirements, before touching the mesh.
		 * Note: Checks topology only, not child geometry, so flipped or degenerate children are allowed.
		 */
		All,
		/** Trust the caller. Input that breaks the requirements could corrupt the mesh. Apply may still reject some of it. */
		None
	};

	EChecks Checks = EChecks::All;

	explicit FMeshRefineTriangles(FDynamicMesh3* MeshIn)
		: Mesh(MeshIn)
	{
	}

	/**
	 * Adds a vertex inside a parent triangle.
	 * @param BaryCoords Coordinates within ParentTriangleID, for attributes. Use AddVertexOnEdge for a vertex on an edge.
	 * @param Position Exact position, if known. Defaults to the BaryCoords point, which is imprecise on slivers.
	 * @return the corner value for the new vertex
	 */
	GEOMETRYCORE_API int32 AddVertex(int32 ParentTriangleID, const FVector3d& BaryCoords, const TOptional<FVector3d>& Position = TOptional<FVector3d>());

	/**
	 * Adds a vertex on a mesh edge, splitting the edge. Every triangle on the edge must be a parent.
	 * @param T Position along the edge, in GetEdgeV order.
	 * @param Position Exact position, if known. Defaults to the point at T along the edge.
	 * @return the corner value for the new vertex
	 */
	GEOMETRYCORE_API int32 AddVertexOnEdge(int32 EdgeID, double T, const TOptional<FVector3d>& Position = TOptional<FVector3d>());

	/**
	 * Adds a vertex on one side of a parent triangle without splitting the mesh edge, leaving a T-junction.
	 * Apply detaches the parent from the edge along that side. The triangle across the edge keeps the edge and is not changed.
	 * Like RemoveTriangle, this can leave non-manifold vertices at the ends of the edge.
	 * The edge must have a triangle across it, and that triangle must not be a parent.
	 * An edge can't have both AddVertexOnSide and AddVertexOnEdge vertices.
	 * @param EdgeID The mesh edge that is the parent's side
	 * @param T Position along the edge, in GetEdgeV order.
	 * @param Position Exact position, if known. Defaults to the point at T along the edge.
	 * @return the corner value for the new vertex
	 */
	GEOMETRYCORE_API int32 AddVertexOnSide(int32 ParentTriangleID, int32 EdgeID, double T, const TOptional<FVector3d>& Position = TOptional<FVector3d>());

	/**
	 * Adds a child triangle subdividing ParentTriangleID.
	 * @param Corners 0, 1, 2 for the parent's own corners, or values returned by AddVertex / AddVertexOnEdge / AddVertexOnSide
	 */
	GEOMETRYCORE_API void AddTriangle(int32 ParentTriangleID, const FIndex3i& Corners);

	/** Clears the added vertices and triangles without freeing memory */
	GEOMETRYCORE_API void Reset();

	/** @return the corner value for VertexID as a corner of ParentTriangleID, or InvalidID if it is not one */
	GEOMETRYCORE_API int32 ParentCorner(int32 ParentTriangleID, int32 VertexID) const;

	/** @return the index of the new vertex that Corner refers to, or InvalidID for a parent corner. New vertices are indexed in the order they were added. */
	static constexpr int32 CornerNewVertexIndex(int32 Corner) { return Corner >= 3 ? Corner - 3 : IndexConstants::InvalidID; }

	/**
	 * Validates the added vertices and triangles as set by Checks, then applies them to the mesh.
	 * @return Ok, or why the input was rejected. On rejection the mesh is unchanged.
	 */
	[[nodiscard]] GEOMETRYCORE_API EMeshResult Apply();

	/** @return the vertex ID of each new vertex after a successful Apply, in the order they were added */
	TConstArrayView<int32> GetNewVertexIDs() const
	{
		return NewVertexIDs;
	}

	/** @return the triangle ID of each child triangle after a successful Apply, in the order they were added */
	TConstArrayView<int32> GetChildTriangleIDs() const
	{
		return ChildTriangleIDs;
	}

	/** @return the parent triangle where the last Apply rejected the input, or InvalidID. Only set if EChecks::All was used. */
	int32 GetRejectedParentTriangle() const
	{
		return RejectedParentTriangle;
	}

private:

	struct FNewVertex
	{
		TOptional<FVector3d> Position;
		/** Coordinates within ParentTriangle. Unused when Edge is set. */
		FVector3d BaryCoords = FVector3d::Zero();
		/** Position along Edge, in GetEdgeV order. Only used when Edge is set. */
		double EdgeT = 0.0;
		/** The parent the vertex is inside, or for bOnSide the parent whose side it is on. Unused for a vertex that splits Edge. */
		int32 ParentTriangle = IndexConstants::InvalidID;
		/** Edge the vertex is on, or InvalidID */
		int32 Edge = IndexConstants::InvalidID;
		/** If true, Edge is not split and ParentTriangle is detached from it */
		bool bOnSide = false;
	};

	struct FTriangle
	{
		/** 0, 1, 2 are the parent's corners, and 3 + N is NewVertices[N] */
		FIndex3i Corners = FIndex3i::Invalid();
		int32 ParentTriangle = IndexConstants::InvalidID;
	};

	/**
	 * Vertices and triangles to add. Validate and Splice need them ordered:
	 * Triangles grouped by parent, in Parents order, and the new vertices on each edge together, in ascending EdgeT.
	 */
	struct FPatch
	{
		TArray<FNewVertex, TInlineAllocator<8>> NewVertices;
		TArray<FTriangle, TInlineAllocator<16>> Triangles;
		/** The triangles being replaced, each listed once */
		TArray<int32, TInlineAllocator<4>> Parents;

		void Reset()
		{
			Parents.Reset();
			NewVertices.Reset();
			Triangles.Reset();
		}
	};

	/** Mesh IDs and parent relations of a spliced patch, in the ordered patch's order */
	struct FSpliceInfo
	{
		struct FNewVertexInfo
		{
			/** Coordinates within Parents.A */
			FVector3d BaryCoords = FVector3d::Zero();
			/** Parent indices of the triangles using the vertex, in Parents order. B is InvalidID if only one does. */
			FIndex2i Parents = FIndex2i(IndexConstants::InvalidID, IndexConstants::InvalidID);
			/** For a vertex on an edge, the edge's vertices in GetEdgeV order. Otherwise InvalidID. */
			FIndex2i EdgeVertices = FIndex2i(IndexConstants::InvalidID, IndexConstants::InvalidID);
			int32 VertexID = IndexConstants::InvalidID;
		};
		TArray<FNewVertexInfo, TInlineAllocator<8>> NewVertices;
		/** Triangle ID of each child */
		TArray<int32, TInlineAllocator<16>> Triangles;
		/** Parent index of each child */
		TArray<int32, TInlineAllocator<16>> TriangleParents;
		/** Vertices of each parent before the splice */
		TArray<FIndex3i, TInlineAllocator<4>> ParentVertices;

		void Reset()
		{
			ParentVertices.Reset();
			NewVertices.Reset();
			Triangles.Reset();
			TriangleParents.Reset();
		}
	};

	/** For each child edge, at index 3 * child + side, the index of the child edge running the other way, or InvalidID */
	using FEdgePartners = TArray<int32, TInlineAllocator<48>>;

	/** Table of child edges that PairChildEdges reuses for each parent */
	using FChildEdgeTable = TFlatIndexTable<TInlineAllocator<64>>;

	static constexpr int32 InvalidID = IndexConstants::InvalidID;

	static constexpr int32 NewVertexCorner(int32 NewVertexIndex) { return 3 + NewVertexIndex; }

	/**
	 * Pairs each edge of Children[Begin, End) with the edge running the other way, writing Partners[3 * child + side].
	 * Edges with no partner get InvalidID.
	 * @param Table reused between calls
	 * @return false if two children use an edge in the same direction or an edge is used more than twice. Pairs the other edges either way.
	 */
	static bool PairChildEdges(const FTriangle* Children, int32 Begin, int32 End, int32* Partners, FChildEdgeTable& Table);

	/** @return the index of ParentTriangleID in Patch.Parents, adding it if new */
	int32 FindOrAddParent(int32 ParentTriangleID);

	/**
	 * @return the patch in the order Validate and Splice need: Patch itself, or OrderedPatch with
	 *   NewVertexOldToNew / TriangleOldToNew filled if anything moved
	 */
	const FPatch& OrderPatch();

	/**
	 * Checks an ordered patch against every requirement. Doesn't modify the mesh.
	 * @param EdgePartnersOut filled with the pairing of the children's interior edges
	 * @param RejectedParentOut parent triangle where the patch was rejected, or InvalidID
	 */
	EMeshResult Validate(const FPatch& InPatch, FEdgePartners* EdgePartnersOut, int32* RejectedParentOut) const;

	/**
	 * Runs cheap checks on an ordered patch, then edits the mesh.
	 * @param EdgePartners from Validate if it ran, otherwise nullptr
	 */
	EMeshResult Splice(const FPatch& InPatch, FSpliceInfo& Info, const int32* EdgePartners);

	/** Updates every attribute for the spliced patch. Custom attribute types are updated through SetVertexFromBary and CopyTriangleValue. */
	void TransferAttributes(const FPatch& InPatch, const FSpliceInfo& Info);

	FDynamicMesh3* Mesh = nullptr;

	/** Added vertices and triangles, in the order they were added */
	FPatch Patch;
	TMap<int32, int32, TInlineSetAllocator<4>> ParentIndexOf;
	/** Index into Patch.Parents of each triangle's parent, parallel to Patch.Triangles */
	TArray<int32, TInlineAllocator<16>> TriangleParentIndex;

	/** Reordered patch, and where each vertex and triangle moved */
	FPatch OrderedPatch;
	TArray<int32> NewVertexOldToNew;
	TArray<int32> TriangleOldToNew;

	FSpliceInfo SpliceInfo;

	TArray<int32, TInlineAllocator<8>> NewVertexIDs;
	TArray<int32, TInlineAllocator<16>> ChildTriangleIDs;
	int32 RejectedParentTriangle = IndexConstants::InvalidID;
};

} // end namespace UE::Geometry
} // end namespace UE
