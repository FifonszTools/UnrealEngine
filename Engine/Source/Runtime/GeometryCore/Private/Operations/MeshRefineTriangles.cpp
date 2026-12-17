// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Operations/MeshRefineTriangles.h"

#include "Algo/StableSort.h"
#include "Containers/Set.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "DynamicMesh/DynamicMeshOverlay.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"

namespace UE
{
namespace Geometry
{

int32 FMeshRefineTriangles::AddVertex(int32 ParentTriangleID, const FVector3d& BaryCoords, const TOptional<FVector3d>& Position)
{
	FindOrAddParent(ParentTriangleID);
	FNewVertex NewVertex;
	NewVertex.ParentTriangle = ParentTriangleID;
	NewVertex.BaryCoords = BaryCoords;
	NewVertex.Position = Position;
	return NewVertexCorner(Patch.NewVertices.Add(MoveTemp(NewVertex)));
}

int32 FMeshRefineTriangles::AddVertexOnEdge(int32 EdgeID, double T, const TOptional<FVector3d>& Position)
{
	FNewVertex NewVertex;
	NewVertex.Edge = EdgeID;
	NewVertex.EdgeT = T;
	NewVertex.Position = Position;
	return NewVertexCorner(Patch.NewVertices.Add(MoveTemp(NewVertex)));
}

int32 FMeshRefineTriangles::AddVertexOnSide(int32 ParentTriangleID, int32 EdgeID, double T, const TOptional<FVector3d>& Position)
{
	FindOrAddParent(ParentTriangleID);
	FNewVertex NewVertex;
	NewVertex.ParentTriangle = ParentTriangleID;
	NewVertex.Edge = EdgeID;
	NewVertex.EdgeT = T;
	NewVertex.bOnSide = true;
	NewVertex.Position = Position;
	return NewVertexCorner(Patch.NewVertices.Add(MoveTemp(NewVertex)));
}

void FMeshRefineTriangles::AddTriangle(int32 ParentTriangleID, const FIndex3i& Corners)
{
	TriangleParentIndex.Add(FindOrAddParent(ParentTriangleID));
	FTriangle Triangle;
	Triangle.ParentTriangle = ParentTriangleID;
	Triangle.Corners = Corners;
	Patch.Triangles.Add(Triangle);
}

int32 FMeshRefineTriangles::FindOrAddParent(int32 ParentTriangleID)
{
	// Fast path for repeating the last parent
	if (!Patch.Parents.IsEmpty() && Patch.Parents.Last() == ParentTriangleID)
	{
		return Patch.Parents.Num() - 1;
	}
	const int32* Found = ParentIndexOf.Find(ParentTriangleID);
	if (Found != nullptr)
	{
		return *Found;
	}
	ParentIndexOf.Add(ParentTriangleID, Patch.Parents.Num());
	return Patch.Parents.Add(ParentTriangleID);
}

void FMeshRefineTriangles::Reset()
{
	Patch.Reset();
	ParentIndexOf.Reset();
	TriangleParentIndex.Reset();
}

int32 FMeshRefineTriangles::ParentCorner(int32 ParentTriangleID, int32 VertexID) const
{
	if (Mesh == nullptr || !Mesh->IsTriangle(ParentTriangleID))
	{
		return InvalidID;
	}
	return Mesh->GetTriangle(ParentTriangleID).IndexOf(VertexID);
}

const FMeshRefineTriangles::FPatch& FMeshRefineTriangles::OrderPatch()
{
	NewVertexOldToNew.Reset();
	TriangleOldToNew.Reset();

	// Each edge's vertices must be contiguous and in ascending EdgeT. Vertices inside triangles can go anywhere.
	const int32 NumNew = Patch.NewVertices.Num();
	bool bVerticesInOrder = true;
	{
		// Fast path for edges in increasing ID order
		int32 LastEdge = InvalidID;
		double LastT = 0.0;
		for (const FNewVertex& NewVertex : Patch.NewVertices)
		{
			if (NewVertex.Edge == InvalidID)
			{
				continue;
			}
			if (NewVertex.Edge < LastEdge || (NewVertex.Edge == LastEdge && NewVertex.EdgeT < LastT))
			{
				bVerticesInOrder = false;
				break;
			}
			LastEdge = NewVertex.Edge;
			LastT = NewVertex.EdgeT;
		}
	}
	if (!bVerticesInOrder)
	{
		// Otherwise any edge order works, as long as no edge reappears after another starts
		bVerticesInOrder = true;
		TSet<int32, DefaultKeyFuncs<int32>, TInlineSetAllocator<8>> ClosedEdges;
		int32 OpenEdge = InvalidID;
		double LastT = 0.0;
		for (const FNewVertex& NewVertex : Patch.NewVertices)
		{
			if (NewVertex.Edge == InvalidID)
			{
				continue;
			}
			if (NewVertex.Edge != OpenEdge)
			{
				if (OpenEdge != InvalidID)
				{
					ClosedEdges.Add(OpenEdge);
				}
				if (ClosedEdges.Contains(NewVertex.Edge))
				{
					bVerticesInOrder = false;
					break;
				}
				OpenEdge = NewVertex.Edge;
			}
			else if (NewVertex.EdgeT < LastT)
			{
				bVerticesInOrder = false;
				break;
			}
			LastT = NewVertex.EdgeT;
		}
	}
	// Triangles must be grouped by parent in Parents order. Keep the added order within a parent.
	const int32 NumChildren = Patch.Triangles.Num();
	bool bTrianglesGrouped = true;
	for (int32 ChildIdx = 1; ChildIdx < NumChildren && bTrianglesGrouped; ++ChildIdx)
	{
		bTrianglesGrouped = TriangleParentIndex[ChildIdx] >= TriangleParentIndex[ChildIdx - 1];
	}
	if (bVerticesInOrder && bTrianglesGrouped)
	{
		return Patch;
	}

	OrderedPatch.Reset();
	OrderedPatch.Parents = Patch.Parents;
	if (bVerticesInOrder)
	{
		OrderedPatch.NewVertices = Patch.NewVertices;
	}
	else
	{
		// Sort by edge, then EdgeT. Interior vertices have Edge == InvalidID and sort first.
		TArray<int32, TInlineAllocator<8>> SourceOfSlot;
		SourceOfSlot.SetNumUninitialized(NumNew);
		for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
		{
			SourceOfSlot[NewIdx] = NewIdx;
		}
		Algo::StableSort(SourceOfSlot, [this](int32 A, int32 B)
		{
			const FNewVertex& VertexA = Patch.NewVertices[A];
			const FNewVertex& VertexB = Patch.NewVertices[B];
			return VertexA.Edge != VertexB.Edge ? VertexA.Edge < VertexB.Edge : VertexA.EdgeT < VertexB.EdgeT;
		});
		NewVertexOldToNew.SetNumUninitialized(NumNew);
		for (int32 Slot = 0; Slot < NumNew; ++Slot)
		{
			OrderedPatch.NewVertices.Add(Patch.NewVertices[SourceOfSlot[Slot]]);
			NewVertexOldToNew[SourceOfSlot[Slot]] = Slot;
		}
	}

	if (!bTrianglesGrouped)
	{
		const int32 NumParents = Patch.Parents.Num();
		TArray<int32, TInlineAllocator<8>> Cursor;
		Cursor.Init(0, NumParents + 1);
		for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
		{
			Cursor[TriangleParentIndex[ChildIdx] + 1]++;
		}
		for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
		{
			Cursor[ParentIdx + 1] += Cursor[ParentIdx];
		}
		TriangleOldToNew.SetNumUninitialized(NumChildren);
		for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
		{
			TriangleOldToNew[ChildIdx] = Cursor[TriangleParentIndex[ChildIdx]]++;
		}
	}
	OrderedPatch.Triangles.SetNum(NumChildren);
	for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
	{
		FTriangle Child = Patch.Triangles[ChildIdx];
		for (int32 Corner = 0; Corner < 3 && !NewVertexOldToNew.IsEmpty(); ++Corner)
		{
			const int32 NewIdx = CornerNewVertexIndex(Child.Corners[Corner]);
			if (NewIdx != InvalidID && NewIdx < NumNew)
			{
				Child.Corners[Corner] = NewVertexCorner(NewVertexOldToNew[NewIdx]);
			}
		}
		OrderedPatch.Triangles[TriangleOldToNew.IsEmpty() ? ChildIdx : TriangleOldToNew[ChildIdx]] = Child;
	}
	return OrderedPatch;
}

EMeshResult FMeshRefineTriangles::Apply()
{
	NewVertexIDs.Reset();
	ChildTriangleIDs.Reset();
	RejectedParentTriangle = InvalidID;
	if (Mesh == nullptr)
	{
		return EMeshResult::Failed_Unsupported;
	}

	const FPatch& Ordered = OrderPatch();
	const int32* EdgePartnerData = nullptr;
	FEdgePartners EdgePartners;
	if (Checks == EChecks::All)
	{
		const EMeshResult Validated = Validate(Ordered, &EdgePartners, &RejectedParentTriangle);
		if (Validated != EMeshResult::Ok)
		{
			return Validated;
		}
		// Pass the validator's interior-edge pairing to the splice
		EdgePartnerData = EdgePartners.GetData();
	}
	const EMeshResult Result = Splice(Ordered, SpliceInfo, EdgePartnerData);
	if (Result != EMeshResult::Ok)
	{
		return Result;
	}

	// Report IDs in the order the vertices and triangles were added
	const int32 NumNew = SpliceInfo.NewVertices.Num();
	NewVertexIDs.SetNumUninitialized(NumNew);
	for (int32 AddedIdx = 0; AddedIdx < NumNew; ++AddedIdx)
	{
		NewVertexIDs[AddedIdx] = SpliceInfo.NewVertices[NewVertexOldToNew.IsEmpty() ? AddedIdx : NewVertexOldToNew[AddedIdx]].VertexID;
	}
	const int32 NumChildren = SpliceInfo.Triangles.Num();
	ChildTriangleIDs.SetNumUninitialized(NumChildren);
	for (int32 AddedIdx = 0; AddedIdx < NumChildren; ++AddedIdx)
	{
		ChildTriangleIDs[AddedIdx] = SpliceInfo.Triangles[TriangleOldToNew.IsEmpty() ? AddedIdx : TriangleOldToNew[AddedIdx]];
	}
	return Result;
}

void FMeshRefineTriangles::TransferAttributes(const FPatch& InPatch, const FSpliceInfo& Info)
{
	FDynamicMeshAttributeSet* Attributes = Mesh->Attributes();
	const int32 NumParents = InPatch.Parents.Num();
	const int32 NumNew = Info.NewVertices.Num();
	const int32 NumChildren = Info.Triangles.Num();

	// Vertex-domain values, blended within the vertex's first parent
	for (const FSpliceInfo::FNewVertexInfo& NewVertex : Info.NewVertices)
	{
		if (NewVertex.Parents.A == InvalidID)
		{
			// Unused vertex. Only possible with checks off.
			continue;
		}
		Attributes->SetVertexAttributesFromBary(NewVertex.VertexID, Info.ParentVertices[NewVertex.Parents.A], NewVertex.BaryCoords);
	}

	// Per-triangle values. Each parent's first child has the parent's ID, so it already holds them.
	for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
	{
		const int32 ParentID = InPatch.Parents[Info.TriangleParents[ChildIdx]];
		if (Info.Triangles[ChildIdx] != ParentID)
		{
			Attributes->CopyTriangleAttributes(ParentID, Info.Triangles[ChildIdx]);
		}
	}

	if (Attributes->NumOverlays() == 0)
	{
		return;
	}

	TArray<FIndex3i, TInlineAllocator<4>> ParentElements;
	ParentElements.SetNumUninitialized(NumParents);
	TArray<bool, TInlineAllocator<8>> bSharedAcrossEdge;
	bSharedAcrossEdge.SetNumUninitialized(NumNew);
	TArray<FIndex2i, TInlineAllocator<8>> NewVertexElements;
	NewVertexElements.SetNumUninitialized(NumNew);

	// Raw pointers for the per-child loop. TArray indexing is range-checked.
	FIndex3i* ParentElementData = ParentElements.GetData();
	const bool* bSharedAcrossEdgeData = bSharedAcrossEdge.GetData();
	FIndex2i* NewVertexElementData = NewVertexElements.GetData();
	const FIndex3i* ParentVertexData = Info.ParentVertices.GetData();
	const FSpliceInfo::FNewVertexInfo* NewVertexInfoData = Info.NewVertices.GetData();
	const int32* TriangleIDData = Info.Triangles.GetData();
	const int32* TriangleParentData = Info.TriangleParents.GetData();
	const FTriangle* ChildData = InPatch.Triangles.GetData();

	auto ElementAtVertex = [ParentElementData, ParentVertexData](int32 ParentIdx, int32 VertexID)
	{
		return ParentElementData[ParentIdx][ParentVertexData[ParentIdx].IndexOf(VertexID)];
	};

	Attributes->EnumerateOverlays([&InPatch, &ParentElements, &bSharedAcrossEdge, &ElementAtVertex,
		NumParents, NumNew, NumChildren, ParentElementData, bSharedAcrossEdgeData, NewVertexElementData, NewVertexInfoData, TriangleIDData,
		TriangleParentData, ChildData](auto* Overlay)
	{
		// Read every parent's elements before setting any child. A parent's first child has the parent's triangle ID.
		for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
		{
			ParentElements[ParentIdx] = Overlay->GetTriangle(InPatch.Parents[ParentIdx]);
		}

		// Give an edge vertex one element for both sides if they share elements at both edge ends (no seam).
		// Otherwise give it one element per side.
		for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
		{
			const FIndex2i& VertexParents = NewVertexInfoData[NewIdx].Parents;
			const FIndex2i& EdgeV = NewVertexInfoData[NewIdx].EdgeVertices;
			bSharedAcrossEdge[NewIdx] = VertexParents.B != InvalidID
				&& ParentElementData[VertexParents.A].A != InvalidID && ParentElementData[VertexParents.B].A != InvalidID
				&& ElementAtVertex(VertexParents.A, EdgeV.A) == ElementAtVertex(VertexParents.B, EdgeV.A)
				&& ElementAtVertex(VertexParents.A, EdgeV.B) == ElementAtVertex(VertexParents.B, EdgeV.B);
			// Created on first use
			NewVertexElementData[NewIdx] = FIndex2i(InvalidID, InvalidID);
		}

		auto GetOrCreateElement = [Overlay, &InPatch, &ElementAtVertex, ParentElementData,
			bSharedAcrossEdgeData, NewVertexElementData, NewVertexInfoData](int32 NewIdx, int32 ParentIdx) -> int32
		{
			const FSpliceInfo::FNewVertexInfo& NewVertex = NewVertexInfoData[NewIdx];
			const int32 Side = (bSharedAcrossEdgeData[NewIdx] || NewVertex.Parents.A == ParentIdx) ? 0 : 1;
			int32& Element = NewVertexElementData[NewIdx][Side];
			if (Element == InvalidID)
			{
				const int32 SourceIdx = NewVertex.Parents[Side];
				if (NewVertex.EdgeVertices.A != InvalidID)
				{
					Element = Overlay->AppendElementFromLerp(
						ElementAtVertex(SourceIdx, NewVertex.EdgeVertices.A),
						ElementAtVertex(SourceIdx, NewVertex.EdgeVertices.B),
						InPatch.NewVertices[NewIdx].EdgeT);
				}
				else
				{
					const FIndex3i& Source = ParentElementData[SourceIdx];
					Element = Overlay->AppendElementFromBary(Source.A, Source.B, Source.C, NewVertex.BaryCoords);
				}
			}
			return Element;
		};

		// Reuse the parent's element at each parent corner of a child, keeping seams along the parents' outer edges.
		// Don't free elements while setting triangles. Every parent element is used by one of its children.
		for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
		{
			const int32 TriangleID = TriangleIDData[ChildIdx];
			const int32 ParentIdx = TriangleParentData[ChildIdx];
			const FIndex3i& Source = ParentElementData[ParentIdx];
			if (Source.A == InvalidID)
			{
				// Parent unset in this layer, so leave the child unset
				Overlay->InitializeNewTriangle(TriangleID);
				continue;
			}

			const FIndex3i& Corners = ChildData[ChildIdx].Corners;
			FIndex3i TriElements;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				TriElements[Corner] = Corners[Corner] < 3 ? Source[Corners[Corner]]
					: GetOrCreateElement(CornerNewVertexIndex(Corners[Corner]), ParentIdx);
			}
			// Elements are the parent's or just appended
			Overlay->SetTriangleUnchecked(TriangleID, TriElements, /*bAllowElementFreeing*/ false);
		}
	});
}

bool FMeshRefineTriangles::PairChildEdges(const FTriangle* Children, int32 Begin, int32 End, int32* Partners, FChildEdgeTable& Table)
{
	// First child edge with each pair of corner values
	FChildEdgeTable::FBatch FirstUse = Table.Begin(3 * (End - Begin));
	bool bPaired = true;
	for (int32 ChildIdx = Begin; ChildIdx < End; ++ChildIdx)
	{
		const FIndex3i& Corners = Children[ChildIdx].Corners;
		for (int32 Side = 0; Side < 3; ++Side)
		{
			const int32 Edge = 3 * ChildIdx + Side;
			const int32 From = Corners[Side];
			const int32 To = Corners[(Side + 1) % 3];
			Partners[Edge] = InvalidID;

			const uint64 Key = (uint64(FMath::Min(From, To)) << 32) | uint64(FMath::Max(From, To));
			bool bFirstRunsBack = false;
			const int32 First = FirstUse.FindOrAdd(Key, Edge, [Children, From, To, &bFirstRunsBack](int32 Other)
			{
				const FIndex3i& OtherCorners = Children[Other / 3].Corners;
				const int32 OtherFrom = OtherCorners[Other % 3];
				const int32 OtherTo = OtherCorners[(Other % 3 + 1) % 3];
				bFirstRunsBack = OtherFrom == To && OtherTo == From;
				return bFirstRunsBack || (OtherFrom == From && OtherTo == To);
			});
			if (First == Edge)
			{
				continue;
			}

			// Pair with the first use if it runs the other way and isn't paired yet.
			// Otherwise the edge is used in the same direction, or a third time.
			if (bFirstRunsBack && Partners[First] == InvalidID)
			{
				Partners[First] = Edge;
				Partners[Edge] = First;
			}
			else
			{
				bPaired = false;
			}
		}
	}
	return bPaired;
}

EMeshResult FMeshRefineTriangles::Validate(const FPatch& InPatch, FEdgePartners* EdgePartnersOut, int32* RejectedParentOut) const
{
	const int32 NumParents = InPatch.Parents.Num();
	const int32 NumNew = InPatch.NewVertices.Num();
	const int32 NumChildren = InPatch.Triangles.Num();
	// Parent triangle under check, reported on rejection
	int32 CheckedParent = InvalidID;
	ON_SCOPE_EXIT
	{
		if (RejectedParentOut != nullptr)
		{
			*RejectedParentOut = CheckedParent;
		}
	};
	if (NumParents == 0)
	{
		return NumNew == 0 && NumChildren == 0 ? EMeshResult::Ok : EMeshResult::Failed_InvalidNeighbourhood;
	}

	constexpr int32 InlineParents = 4;
	constexpr int32 InlineNewVertices = 8;

	//
	// Reject a parent that isn't a mesh triangle or appears twice in Parents
	//

	constexpr int32 MaxScannedParents = 8;
	const bool bMapParents = NumParents > MaxScannedParents;
	TMap<int32, int32, TInlineSetAllocator<InlineParents>> ParentIndexMap;
	TArray<FIndex3i, TInlineAllocator<InlineParents>> ParentVertices;
	TArray<FIndex3i, TInlineAllocator<InlineParents>> ParentEdges;
	ParentVertices.SetNumUninitialized(NumParents);
	ParentEdges.SetNumUninitialized(NumParents);
	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		const int32 ParentID = InPatch.Parents[ParentIdx];
		CheckedParent = ParentID;
		if (!Mesh->IsTriangle(ParentID))
		{
			return EMeshResult::Failed_NotATriangle;
		}
		if (bMapParents)
		{
			if (ParentIndexMap.Contains(ParentID))
			{
				return EMeshResult::Failed_FoundDuplicateTriangle;
			}
			ParentIndexMap.Add(ParentID, ParentIdx);
		}
		else
		{
			for (int32 Other = 0; Other < ParentIdx; ++Other)
			{
				if (InPatch.Parents[Other] == ParentID)
				{
					return EMeshResult::Failed_FoundDuplicateTriangle;
				}
			}
		}
		ParentVertices[ParentIdx] = Mesh->Triangles[ParentID];
		ParentEdges[ParentIdx] = Mesh->TriangleEdges[ParentID];
	}
	// Index of TriangleID in InPatch.Parents, or InvalidID
	auto FindParentIndex = [&ParentIndexMap, &InPatch, bMapParents, NumParents](int32 TriangleID) -> int32
	{
		if (bMapParents)
		{
			const int32* Found = ParentIndexMap.Find(TriangleID);
			return Found != nullptr ? *Found : InvalidID;
		}
		for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
		{
			if (InPatch.Parents[ParentIdx] == TriangleID)
			{
				return ParentIdx;
			}
		}
		return InvalidID;
	};

	//
	// Reject children that aren't grouped by parent in Parents order, and a child whose corners repeat or are out of range.
	// Also reject a parent with no children.
	//

	TArray<int32, TInlineAllocator<InlineParents + 1>> GroupStart;
	GroupStart.SetNumUninitialized(NumParents + 1);
	{
		int32 Group = 0;
		GroupStart[0] = 0;
		for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
		{
			const FTriangle& Child = InPatch.Triangles[ChildIdx];
			CheckedParent = Child.ParentTriangle;
			while (Child.ParentTriangle != InPatch.Parents[Group])
			{
				if (++Group == NumParents)
				{
					return FindParentIndex(Child.ParentTriangle) == InvalidID ? EMeshResult::Failed_NotATriangle : EMeshResult::Failed_InvalidNeighbourhood;
				}
				GroupStart[Group] = ChildIdx;
			}
			const FIndex3i& Corners = Child.Corners;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				if (Corners[Corner] < 0 || Corners[Corner] >= 3 + NumNew)
				{
					return EMeshResult::Failed_NotAVertex;
				}
			}
			if (Corners.A == Corners.B || Corners.B == Corners.C || Corners.C == Corners.A)
			{
				return EMeshResult::Failed_InvalidNeighbourhood;
			}
		}
		for (int32 Rest = Group + 1; Rest <= NumParents; ++Rest)
		{
			GroupStart[Rest] = NumChildren;
		}
	}
	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		if (GroupStart[ParentIdx] == GroupStart[ParentIdx + 1])
		{
			CheckedParent = InPatch.Parents[ParentIdx];
			return EMeshResult::Failed_InvalidNeighbourhood;
		}
	}

	//
	// Reject a new vertex whose ParentTriangle isn't a parent, or that splits an edge with a triangle that isn't a parent.
	// Reject a side vertex unless its edge is a side of its parent and the triangle across the edge exists and isn't a parent.
	// Also reject an edge's new vertices if they aren't listed together in ascending EdgeT, or mix side vertices with others.
	//

	// The new vertices on one edge
	struct FEdgeRun
	{
		/** Parent index of each triangle on the edge, InvalidID if none. For side vertices, only their parent, in A. */
		FIndex2i Parents;
		/** The edge's side index in each of those parents */
		FIndex2i Sides;
		int32 EdgeVertexA;
		int32 NumVertices;
		bool bOnSide;
	};
	TArray<FEdgeRun, TInlineAllocator<InlineNewVertices>> Runs;
	// Per new vertex: its parent index if inside a triangle, else its run and its index along the run from the edge's A end
	struct FVertexPlace
	{
		int32 ParentOrRun;
		int32 Along;
	};
	TArray<FVertexPlace, TInlineAllocator<InlineNewVertices>> Places;
	Places.SetNumUninitialized(NumNew);
	// Run index for each parent side. Seeing a side twice means its edge's vertices aren't contiguous.
	TArray<int32, TInlineAllocator<3 * InlineParents>> SideRun;
	SideRun.Init(InvalidID, 3 * NumParents);
	// Number of new vertices inside each parent
	TArray<int32, TInlineAllocator<InlineParents>> NumInsideVertices;
	NumInsideVertices.Init(0, NumParents);
	{
		int32 RunEdge = InvalidID;
		double LastT = 0.0;
		for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
		{
			const FNewVertex& NewVertex = InPatch.NewVertices[NewIdx];
			if (NewVertex.Edge == InvalidID)
			{
				CheckedParent = NewVertex.ParentTriangle;
				// Only AddVertexOnEdge leaves ParentTriangle unset
				if (NewVertex.bOnSide || NewVertex.ParentTriangle == InvalidID)
				{
					return EMeshResult::Failed_NotAnEdge;
				}
				const int32 ParentIdx = FindParentIndex(NewVertex.ParentTriangle);
				if (ParentIdx == InvalidID)
				{
					return EMeshResult::Failed_NotATriangle;
				}
				Places[NewIdx] = { ParentIdx, InvalidID };
				NumInsideVertices[ParentIdx]++;
				continue;
			}
			if (NewVertex.Edge != RunEdge)
			{
				CheckedParent = NewVertex.bOnSide ? NewVertex.ParentTriangle : InvalidID;
				if (!Mesh->IsEdge(NewVertex.Edge))
				{
					return EMeshResult::Failed_NotAnEdge;
				}
				RunEdge = NewVertex.Edge;
				FEdgeRun& Run = Runs.Emplace_GetRef();
				Run.Parents = FIndex2i(InvalidID, InvalidID);
				Run.Sides = FIndex2i(InvalidID, InvalidID);
				Run.EdgeVertexA = Mesh->Edges[RunEdge].Vert.A;
				Run.NumVertices = 0;
				Run.bOnSide = NewVertex.bOnSide;
				const FIndex2i EdgeTris = Mesh->Edges[RunEdge].Tri;
				if (NewVertex.bOnSide)
				{
					CheckedParent = NewVertex.ParentTriangle;
					const int32 ParentIdx = FindParentIndex(NewVertex.ParentTriangle);
					if (ParentIdx == InvalidID)
					{
						return EMeshResult::Failed_NotATriangle;
					}
					const int32 Side = ParentEdges[ParentIdx].IndexOf(RunEdge);
					const int32 AcrossTriangle = EdgeTris.A == NewVertex.ParentTriangle ? EdgeTris.B : EdgeTris.A;
					if (Side == InvalidID || AcrossTriangle == InvalidID || FindParentIndex(AcrossTriangle) != InvalidID
						|| SideRun[3 * ParentIdx + Side] != InvalidID)
					{
						return EMeshResult::Failed_InvalidNeighbourhood;
					}
					SideRun[3 * ParentIdx + Side] = Runs.Num() - 1;
					Run.Parents.A = ParentIdx;
					Run.Sides.A = Side;
				}
				for (int32 Which = 0; Which < 2 && !NewVertex.bOnSide; ++Which)
				{
					if (EdgeTris[Which] == InvalidID)
					{
						continue;
					}
					const int32 ParentIdx = FindParentIndex(EdgeTris[Which]);
					if (ParentIdx == InvalidID)
					{
						// Report the parent on the other side of the edge
						const int32 OtherTriangle = EdgeTris[1 - Which];
						CheckedParent = FindParentIndex(OtherTriangle) != InvalidID ? OtherTriangle : InvalidID;
						return EMeshResult::Failed_InvalidNeighbourhood;
					}
					CheckedParent = EdgeTris[Which];
					const int32 Side = ParentEdges[ParentIdx].IndexOf(RunEdge);
					if (SideRun[3 * ParentIdx + Side] != InvalidID)
					{
						return EMeshResult::Failed_InvalidNeighbourhood;
					}
					SideRun[3 * ParentIdx + Side] = Runs.Num() - 1;
					Run.Parents[Which] = ParentIdx;
					Run.Sides[Which] = Side;
				}
			}
			else
			{
				const FEdgeRun& Run = Runs.Last();
				const int32 RunParentIdx = Run.Parents.A != InvalidID ? Run.Parents.A : Run.Parents.B;
				const int32 RunParent = RunParentIdx != InvalidID ? InPatch.Parents[RunParentIdx] : InvalidID;
				const bool bSameKind = NewVertex.bOnSide == Run.bOnSide && (!Run.bOnSide || NewVertex.ParentTriangle == RunParent);
				if (!bSameKind || NewVertex.EdgeT < LastT)
				{
					CheckedParent = RunParent;
					return EMeshResult::Failed_InvalidNeighbourhood;
				}
			}
			LastT = NewVertex.EdgeT;
			Places[NewIdx] = { Runs.Num() - 1, Runs.Last().NumVertices++ };
		}
	}

	//
	// Check each parent's children.
	// Reject a child corner that isn't one of the parent's corners or new vertices, and children that overlap or repeat.
	// Require each piece of each side to be covered once, in the parent's winding.
	// Require each interior edge to be used once in each direction, and the children to form one disk.
	//

	// Two parents can only share a child edge along a common side, so one parent at a time is enough. Work in corner values.
	FChildEdgeTable ChildEdgeTable;
	// Per child edge, the child edge running the other way, or InvalidID
	FEdgePartners LocalEdgePartners;
	FEdgePartners& EdgePartners = EdgePartnersOut != nullptr ? *EdgePartnersOut : LocalEdgePartners;
	EdgePartners.SetNumUninitialized(3 * NumChildren);
	TArray<int32, TInlineAllocator<InlineNewVertices>> NewVertexUses;
	NewVertexUses.Init(0, NumNew);
	// Children reached so far by walking shared edges, and the walk's stack
	TArray<bool, TInlineAllocator<16>> ChildReached;
	ChildReached.Init(false, NumChildren);
	TArray<int32, TInlineAllocator<16>> ChildStack;
	// Raw pointers for the per-edge loops. TArray indexing is range-checked.
	int32* EdgePartnerData = EdgePartners.GetData();
	int32* NewVertexUsesData = NewVertexUses.GetData();
	const FVertexPlace* PlacesData = Places.GetData();
	const FEdgeRun* RunsData = Runs.GetData();
	const FTriangle* ChildData = InPatch.Triangles.GetData();

	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		CheckedParent = InPatch.Parents[ParentIdx];
		const FIndex3i& ParentVerts = ParentVertices[ParentIdx];
		const FIndex3i SideRuns(SideRun[3 * ParentIdx], SideRun[3 * ParentIdx + 1], SideRun[3 * ParentIdx + 2]);
		FIndex3i NumPieces;
		for (int32 Side = 0; Side < 3; ++Side)
		{
			NumPieces[Side] = SideRuns[Side] == InvalidID ? 1 : RunsData[SideRuns[Side]].NumVertices + 1;
		}
		// Position of a corner value along a parent side, in pieces from the side's first corner. The second corner is at NumPieces.
		// InvalidID if not on the side.
		auto PlaceOnSide = [&ParentVerts, &SideRuns, &NumPieces, PlacesData, RunsData](int32 Corner, int32 Side) -> int32
		{
			if (Corner < 3)
			{
				return Corner == Side ? 0 : (Corner == (Side + 1) % 3 ? NumPieces[Side] : InvalidID);
			}
			const FVertexPlace& Place = PlacesData[Corner - 3];
			if (Place.Along == InvalidID || Place.ParentOrRun != SideRuns[Side])
			{
				return InvalidID;
			}
			return RunsData[Place.ParentOrRun].EdgeVertexA == ParentVerts[Side] ? Place.Along + 1 : NumPieces[Side] - 1 - Place.Along;
		};

		const int32 GroupBegin = GroupStart[ParentIdx];
		const int32 GroupEnd = GroupStart[ParentIdx + 1];
		for (int32 ChildIdx = GroupBegin; ChildIdx < GroupEnd; ++ChildIdx)
		{
			const FIndex3i& Corners = ChildData[ChildIdx].Corners;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				if (Corners[Corner] < 3)
				{
					continue;
				}
				// A new-vertex corner must have this parent as its ParentTriangle, or lie on an edge that is one of its sides
				const int32 NewIdx = Corners[Corner] - 3;
				const FVertexPlace& Place = PlacesData[NewIdx];
				if (Place.Along == InvalidID ? Place.ParentOrRun != ParentIdx : !RunsData[Place.ParentOrRun].Parents.Contains(ParentIdx))
				{
					return EMeshResult::Failed_InvalidNeighbourhood;
				}
				NewVertexUsesData[NewIdx]++;
			}
		}

		// Children that use an edge in the same direction overlap
		if (!PairChildEdges(ChildData, GroupBegin, GroupEnd, EdgePartnerData, ChildEdgeTable))
		{
			return EMeshResult::Failed_InvalidNeighbourhood;
		}
		// Reject two children with the same three vertices, wound opposite ways
		for (int32 ChildIdx = GroupBegin; ChildIdx < GroupEnd; ++ChildIdx)
		{
			const int32 Partner0 = EdgePartnerData[3 * ChildIdx];
			const int32 Partner1 = EdgePartnerData[3 * ChildIdx + 1];
			const int32 Partner2 = EdgePartnerData[3 * ChildIdx + 2];
			if (Partner0 != InvalidID && Partner1 != InvalidID && Partner2 != InvalidID
				&& Partner0 / 3 == Partner1 / 3 && Partner0 / 3 == Partner2 / 3)
			{
				return EMeshResult::Failed_FoundDuplicateTriangle;
			}
		}

		FIndex3i CoveredPieces(0, 0, 0);
		for (int32 ChildIdx = GroupBegin; ChildIdx < GroupEnd; ++ChildIdx)
		{
			const FIndex3i& Corners = ChildData[ChildIdx].Corners;
			for (int32 Side = 0; Side < 3; ++Side)
			{
				const int32 From = Corners[Side];
				const int32 To = Corners[(Side + 1) % 3];
				// Only edges between two boundary vertices of the parent can lie along a side
				const bool bFromInside = From >= 3 && PlacesData[From - 3].Along == InvalidID;
				const bool bToInside = To >= 3 && PlacesData[To - 3].Along == InvalidID;
				bool bAlongParentSide = false;
				for (int32 ParentSide = 0; ParentSide < 3 && !bAlongParentSide && !bFromInside && !bToInside; ++ParentSide)
				{
					const int32 FromPlace = PlaceOnSide(From, ParentSide);
					const int32 ToPlace = PlaceOnSide(To, ParentSide);
					if (FromPlace == InvalidID || ToPlace == InvalidID)
					{
						continue;
					}
					// A child edge along a side must be a single piece, in the parent's winding
					if (ToPlace != FromPlace + 1)
					{
						return EMeshResult::Failed_InvalidNeighbourhood;
					}
					CoveredPieces[ParentSide]++;
					bAlongParentSide = true;
				}

				// An interior edge needs a partner in the other direction
				if (!bAlongParentSide && EdgePartnerData[3 * ChildIdx + Side] == InvalidID)
				{
					return EMeshResult::Failed_InvalidNeighbourhood;
				}
			}
		}
		// Duplicates were already rejected, so a full count means every piece is covered
		if (CoveredPieces.A != NumPieces.A || CoveredPieces.B != NumPieces.B || CoveredPieces.C != NumPieces.C)
		{
			return EMeshResult::Failed_InvalidNeighbourhood;
		}

		// A disk triangulated with B boundary vertices and I inside vertices has 2I + B - 2 triangles
		if (GroupEnd - GroupBegin != 2 * NumInsideVertices[ParentIdx] + NumPieces.A + NumPieces.B + NumPieces.C - 2)
		{
			return EMeshResult::Failed_InvalidNeighbourhood;
		}

		// Reject children that don't all connect through shared edges.
		// Connected children with that triangle count form one disk, with no closed piece apart from it or touching it only at vertices.
		bool* ChildReachedData = ChildReached.GetData();
		int32 NumReached = 1;
		ChildReachedData[GroupBegin] = true;
		ChildStack.Reset();
		ChildStack.Add(GroupBegin);
		while (!ChildStack.IsEmpty())
		{
			const int32 ChildIdx = ChildStack.Pop(EAllowShrinking::No);
			for (int32 Side = 0; Side < 3; ++Side)
			{
				const int32 Partner = EdgePartnerData[3 * ChildIdx + Side];
				if (Partner != InvalidID && !ChildReachedData[Partner / 3])
				{
					ChildReachedData[Partner / 3] = true;
					++NumReached;
					ChildStack.Add(Partner / 3);
				}
			}
		}
		if (NumReached != GroupEnd - GroupBegin)
		{
			return EMeshResult::Failed_InvalidNeighbourhood;
		}
	}

	//
	// Reject an unused new vertex, and a vertex whose triangle count would pass the 16-bit reference count limit
	//

	for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
	{
		if (NewVertexUses[NewIdx] == 0)
		{
			const FNewVertex& NewVertex = InPatch.NewVertices[NewIdx];
			CheckedParent = NewVertex.Edge == InvalidID ? NewVertex.ParentTriangle : InvalidID;
			return EMeshResult::Failed_InvalidNeighbourhood;
		}
	}
	CheckedParent = InvalidID;

	// Reference counts are 16-bit.
	// Each child adds at most one per vertex, so only count exactly when the patch could reach the limit.
	int32 MaxCornerRefCount = 1;
	for (const FIndex3i& ParentTri : ParentVertices)
	{
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			MaxCornerRefCount = FMath::Max(MaxCornerRefCount, Mesh->VertexRefCounts.GetRawRefCount(ParentTri[Corner]));
		}
	}
	if (MaxCornerRefCount + NumChildren >= FRefCountVector::INVALID_REF_COUNT)
	{
		// Keyed by vertex ID. New vertices use MaxVertexID + index.
		const int32 NewKeyBase = Mesh->MaxVertexID();
		TMap<int32, int32> VertexTriangleDelta;
		for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				VertexTriangleDelta.FindOrAdd(ParentVertices[ParentIdx][Corner])--;
			}
			for (int32 ChildIdx = GroupStart[ParentIdx]; ChildIdx < GroupStart[ParentIdx + 1]; ++ChildIdx)
			{
				const FIndex3i& Corners = InPatch.Triangles[ChildIdx].Corners;
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					VertexTriangleDelta.FindOrAdd(Corners[Corner] < 3 ? ParentVertices[ParentIdx][Corners[Corner]] : NewKeyBase + Corners[Corner] - 3)++;
				}
			}
		}
		for (const TPair<int32, int32>& Pair : VertexTriangleDelta)
		{
			const int32 RefCount = Pair.Key < NewKeyBase ? Mesh->VertexRefCounts.GetRawRefCount(Pair.Key) : 1;
			if (RefCount + Pair.Value >= FRefCountVector::INVALID_REF_COUNT)
			{
				return EMeshResult::Failed_HitValenceLimit;
			}
		}
	}

	return EMeshResult::Ok;
}

EMeshResult FMeshRefineTriangles::Splice(const FPatch& InPatch, FSpliceInfo& Info, const int32* EdgePartners)
{
	Info.Reset();
	const int32 NumParents = InPatch.Parents.Num();
	const int32 NumNew = InPatch.NewVertices.Num();
	const int32 NumChildren = InPatch.Triangles.Num();
	if (NumParents == 0 && NumNew == 0 && NumChildren == 0)
	{
		return EMeshResult::Ok;
	}

	constexpr int32 InlineParents = 4;
	constexpr int32 InlineNewVertices = 8;

	//
	// Cheap checks. The mesh and Info are untouched until they pass. Validate covers the rest.
	//

	for (const int32 ParentID : InPatch.Parents)
	{
		if (!Mesh->IsTriangle(ParentID))
		{
			return EMeshResult::Failed_NotATriangle;
		}
	}

	// Children must be grouped by parent in Parents order. Every parent must have children.
	if (NumParents == 0 || NumChildren == 0)
	{
		return EMeshResult::Failed_InvalidNeighbourhood;
	}
	TArray<int32, TInlineAllocator<InlineParents + 1>> GroupStart;
	GroupStart.SetNumUninitialized(NumParents + 1);
	{
		bool bAnyEmptyGroup = false;
		int32 Group = 0;
		GroupStart[0] = 0;
		for (int32 ChildIdx = 0; ChildIdx < NumChildren; ++ChildIdx)
		{
			const FTriangle& Child = InPatch.Triangles[ChildIdx];
			while (Child.ParentTriangle != InPatch.Parents[Group])
			{
				bAnyEmptyGroup |= GroupStart[Group] == ChildIdx;
				if (++Group == NumParents)
				{
					return EMeshResult::Failed_InvalidNeighbourhood;
				}
				GroupStart[Group] = ChildIdx;
			}
			const FIndex3i& Corners = Child.Corners;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				if (Corners[Corner] < 0 || Corners[Corner] >= 3 + NumNew)
				{
					return EMeshResult::Failed_NotAVertex;
				}
			}
			if (Corners.A == Corners.B || Corners.B == Corners.C || Corners.C == Corners.A)
			{
				return EMeshResult::Failed_InvalidNeighbourhood;
			}
		}
		bAnyEmptyGroup |= Group + 1 < NumParents || GroupStart[Group] == NumChildren;
		for (int32 Rest = Group + 1; Rest <= NumParents; ++Rest)
		{
			GroupStart[Rest] = NumChildren;
		}
		if (bAnyEmptyGroup)
		{
			return EMeshResult::Failed_InvalidNeighbourhood;
		}
	}
	for (const FNewVertex& NewVertex : InPatch.NewVertices)
	{
		// Only AddVertexOnEdge leaves ParentTriangle unset
		if (NewVertex.Edge == InvalidID && (NewVertex.bOnSide || NewVertex.ParentTriangle == InvalidID))
		{
			return EMeshResult::Failed_NotAnEdge;
		}
		if (NewVertex.Edge != InvalidID ? !Mesh->IsEdge(NewVertex.Edge) : !Mesh->IsTriangle(NewVertex.ParentTriangle))
		{
			return NewVertex.Edge != InvalidID ? EMeshResult::Failed_NotAnEdge : EMeshResult::Failed_NotATriangle;
		}
		if (NewVertex.bOnSide)
		{
			if (!Mesh->IsTriangle(NewVertex.ParentTriangle))
			{
				return EMeshResult::Failed_NotATriangle;
			}
			// The side must be an edge of the parent, with a triangle across it to keep the edge
			if (!Mesh->TriangleEdges[NewVertex.ParentTriangle].Contains(NewVertex.Edge) || Mesh->Edges[NewVertex.Edge].Tri.B == InvalidID)
			{
				return EMeshResult::Failed_InvalidNeighbourhood;
			}
		}
	}

	// Fully validate unchecked patches in slow-check builds
	checkSlow(EdgePartners != nullptr || Validate(InPatch, nullptr, nullptr) == EMeshResult::Ok);

	Info.ParentVertices.SetNumUninitialized(NumParents);
	TArray<FIndex3i, TInlineAllocator<InlineParents>> ParentEdges;
	ParentEdges.SetNumUninitialized(NumParents);
	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		const int32 ParentID = InPatch.Parents[ParentIdx];
		Info.ParentVertices[ParentIdx] = Mesh->Triangles[ParentID];
		ParentEdges[ParentIdx] = Mesh->TriangleEdges[ParentID];
	}

	//
	// Validation done. The mesh is modified from here on, and nothing can fail.
	//

	//
	// Append the new vertices, then split every edge that has new vertices on it.
	// For side vertices, detach the parent from the edge.
	//

	// Per new vertex: its ID and, for an edge vertex, its neighbors and adjacent pieces along the edge in A to B order.
	// EndA is the edge's original A vertex, which splitting can change.
	struct FNewVertexScratch
	{
		int32 VertexID;
		int32 Edge;
		int32 EndA;
		int32 PrevVertex;
		int32 NextVertex;
		int32 PrevPiece;
		int32 NextPiece;
		bool bOnSide;
	};
	TArray<FNewVertexScratch, TInlineAllocator<InlineNewVertices>> Scratch;
	Scratch.SetNumUninitialized(NumNew);
	Info.NewVertices.SetNum(NumNew);
	for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
	{
		const FNewVertex& NewVertex = InPatch.NewVertices[NewIdx];
		FSpliceInfo::FNewVertexInfo& NewVertexInfo = Info.NewVertices[NewIdx];
		FVertexInfo VertexInfo;
		if (NewVertex.Edge != InvalidID)
		{
			// Interpolate along the edge, before it is split
			const FIndex2i EdgeV = Mesh->Edges[NewVertex.Edge].Vert;
			NewVertexInfo.EdgeVertices = EdgeV;
			const double WeightA = 1.0 - NewVertex.EdgeT;
			const double WeightB = NewVertex.EdgeT;
			VertexInfo.Position = WeightA * Mesh->Vertices[EdgeV.A] + WeightB * Mesh->Vertices[EdgeV.B];
			VertexInfo.bHaveN = Mesh->HasVertexNormals();
			if (VertexInfo.bHaveN)
			{
				VertexInfo.Normal = (float)WeightA * Mesh->GetVertexNormal(EdgeV.A) + (float)WeightB * Mesh->GetVertexNormal(EdgeV.B);
				Normalize(VertexInfo.Normal);
			}
			VertexInfo.bHaveC = Mesh->HasVertexColors();
			if (VertexInfo.bHaveC)
			{
				VertexInfo.Color = (float)WeightA * Mesh->GetVertexColor(EdgeV.A) + (float)WeightB * Mesh->GetVertexColor(EdgeV.B);
			}
			VertexInfo.bHaveUV = Mesh->HasVertexUVs();
			if (VertexInfo.bHaveUV)
			{
				VertexInfo.UV = (float)WeightA * Mesh->GetVertexUV(EdgeV.A) + (float)WeightB * Mesh->GetVertexUV(EdgeV.B);
			}
		}
		else
		{
			NewVertexInfo.BaryCoords = NewVertex.BaryCoords;
			Mesh->GetTriBaryPoint(NewVertex.ParentTriangle, NewVertex.BaryCoords.X, NewVertex.BaryCoords.Y, NewVertex.BaryCoords.Z, VertexInfo);
		}
		if (NewVertex.Position.IsSet())
		{
			VertexInfo.Position = NewVertex.Position.GetValue();
		}
		NewVertexInfo.VertexID = Mesh->AppendVertex(VertexInfo);
		Scratch[NewIdx].VertexID = NewVertexInfo.VertexID;
		Scratch[NewIdx].Edge = NewVertex.Edge;
		Scratch[NewIdx].bOnSide = NewVertex.bOnSide;
	}

	// A split edge keeps its ID for the piece at its A end. The other pieces are new edges with empty triangle slots.
	// A side with side vertices gets new edges for all its pieces, and the mesh edge keeps only the triangle across it.
	TArray<int32, TInlineAllocator<InlineNewVertices>> Chain;
	auto SplitChain = [this, &Scratch, &Chain, &InPatch]()
	{
		const int32 EdgeID = Scratch[Chain[0]].Edge;
		const FIndex2i EdgeV = Mesh->Edges[EdgeID].Vert;
		if (Scratch[Chain[0]].bOnSide)
		{
			// A boundary edge has its triangle in slot A
			FIndex2i& EdgeTris = Mesh->Edges[EdgeID].Tri;
			if (EdgeTris.A == InPatch.NewVertices[Chain[0]].ParentTriangle)
			{
				EdgeTris.A = EdgeTris.B;
			}
			EdgeTris.B = InvalidID;
			Scratch[Chain[0]].PrevPiece = Mesh->AddEdgeInternal(EdgeV.A, Scratch[Chain[0]].VertexID, InvalidID, InvalidID);
		}
		else
		{
			Mesh->ReplaceEdgeVertex(EdgeID, EdgeV.B, Scratch[Chain[0]].VertexID);
			Mesh->VertexEdgeLists.Remove(EdgeV.B, EdgeID);
			Mesh->VertexEdgeLists.Insert(Scratch[Chain[0]].VertexID, EdgeID);
			Scratch[Chain[0]].PrevPiece = EdgeID;
		}
		Scratch[Chain[0]].PrevVertex = InvalidID;
		for (int32 Link = 0; Link < Chain.Num(); ++Link)
		{
			FNewVertexScratch& Vertex = Scratch[Chain[Link]];
			Vertex.EndA = EdgeV.A;
			const bool bLast = Link + 1 == Chain.Num();
			const int32 NextVertexID = bLast ? EdgeV.B : Scratch[Chain[Link + 1]].VertexID;
			const int32 Piece = Mesh->AddEdgeInternal(Vertex.VertexID, NextVertexID, InvalidID, InvalidID);
			Vertex.NextVertex = bLast ? InvalidID : Chain[Link + 1];
			Vertex.NextPiece = Piece;
			if (!bLast)
			{
				Scratch[Chain[Link + 1]].PrevVertex = Chain[Link];
				Scratch[Chain[Link + 1]].PrevPiece = Piece;
			}
		}
		Chain.Reset();
	};
	for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
	{
		const int32 EdgeID = Scratch[NewIdx].Edge;
		if (EdgeID == InvalidID)
		{
			continue;
		}
		if (!Chain.IsEmpty() && Scratch[Chain[0]].Edge != EdgeID)
		{
			SplitChain();
		}
		Chain.Add(NewIdx);
	}
	if (!Chain.IsEmpty())
	{
		SplitChain();
	}

	//
	// Write the child triangles one parent's group at a time, giving each group's first child the parent's ID.
	// Reuse the side or its split pieces for an edge along a parent side.
	// Create each interior edge at its first use and find it at its second.
	//

	Info.Triangles.SetNumUninitialized(NumChildren);
	Info.TriangleParents.SetNumUninitialized(NumChildren);
	TArray<int32, TInlineAllocator<InlineNewVertices>> NewVertexUses;
	NewVertexUses.Init(0, NumNew);
	TArray<int32, TInlineAllocator<3 * InlineParents>> CornerUses;
	CornerUses.Init(0, 3 * NumParents);
	const bool bHasGroups = Mesh->HasTriangleGroups();

	auto FillEmptySlot = [this](int32 EdgeID, int32 TriangleID)
	{
		FIndex2i& EdgeTris = Mesh->Edges[EdgeID].Tri;
		if (EdgeTris.A == InvalidID)
		{
			EdgeTris.A = TriangleID;
		}
		else
		{
			checkSlow(EdgeTris.B == InvalidID);
			EdgeTris.B = TriangleID;
		}
	};
	// Partners of interior edges come from Validate. Without it, PairChildEdges runs per parent.
	FEdgePartners LocalEdgePartners;
	FChildEdgeTable ChildEdgeTable;
	if (EdgePartners == nullptr)
	{
		LocalEdgePartners.SetNumUninitialized(3 * NumChildren);
	}
	// Mesh edge of each child edge, at 3 * child + side. Set for interior edges only.
	TArray<int32, TInlineAllocator<48>> ChildEdgeIDs;
	ChildEdgeIDs.SetNumUninitialized(3 * NumChildren);

	// Raw pointers for the per-child loop. TArray indexing is range-checked.
	const int32* ParentData = InPatch.Parents.GetData();
	const FIndex3i* ParentVertexData = Info.ParentVertices.GetData();
	const FIndex3i* ParentEdgeData = ParentEdges.GetData();
	const int32* GroupStartData = GroupStart.GetData();
	const FTriangle* ChildData = InPatch.Triangles.GetData();
	const FNewVertexScratch* ScratchData = Scratch.GetData();
	int32* CornerUseData = CornerUses.GetData();
	int32* NewVertexUseData = NewVertexUses.GetData();
	FSpliceInfo::FNewVertexInfo* NewVertexInfoData = Info.NewVertices.GetData();
	int32* TriangleIDData = Info.Triangles.GetData();
	int32* TriangleParentData = Info.TriangleParents.GetData();
	int32* LocalEdgePartnerData = LocalEdgePartners.GetData();
	const int32* EdgePartnerData = EdgePartners != nullptr ? EdgePartners : LocalEdgePartnerData;
	int32* ChildEdgeIDData = ChildEdgeIDs.GetData();
	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		const int32 ParentID = ParentData[ParentIdx];
		const FIndex3i& ParentVerts = ParentVertexData[ParentIdx];
		const FIndex3i& Sides = ParentEdgeData[ParentIdx];
		const int32 GroupBegin = GroupStartData[ParentIdx];
		const int32 GroupEnd = GroupStartData[ParentIdx + 1];
		if (EdgePartners == nullptr)
		{
			// With unchecked input, edges that fail to pair stay unpaired
			PairChildEdges(ChildData, GroupBegin, GroupEnd, LocalEdgePartnerData, ChildEdgeTable);
		}
		for (int32 ChildIdx = GroupBegin; ChildIdx < GroupEnd; ++ChildIdx)
		{
			const FIndex3i& Refs = ChildData[ChildIdx].Corners;
			FIndex3i TriVerts;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Ref = Refs[Corner];
				if (Ref < 3)
				{
					TriVerts[Corner] = ParentVerts[Ref];
					CornerUseData[3 * ParentIdx + Ref]++;
					continue;
				}
				const int32 NewIdx = Ref - 3;
				TriVerts[Corner] = ScratchData[NewIdx].VertexID;
				NewVertexUseData[NewIdx]++;
				// One parent for a vertex inside a triangle, two for a vertex on an interior edge
				FIndex2i& VertexParents = NewVertexInfoData[NewIdx].Parents;
				if (VertexParents.A == InvalidID)
				{
					VertexParents.A = ParentIdx;
				}
				else if (VertexParents.A != ParentIdx && VertexParents.B == InvalidID)
				{
					VertexParents.B = ParentIdx;
				}
			}

			int32 TriangleID;
			if (ChildIdx == GroupBegin)
			{
				Mesh->SetTriangleInternal(ParentID, TriVerts.A, TriVerts.B, TriVerts.C);
				TriangleID = ParentID;
			}
			else
			{
				TriangleID = Mesh->AddTriangleInternal(TriVerts.A, TriVerts.B, TriVerts.C, InvalidID, InvalidID, InvalidID);
				if (bHasGroups)
				{
					Mesh->TriangleGroups->InsertAt(Mesh->TriangleGroups.GetValue()[ParentID], TriangleID);
				}
			}
			TriangleIDData[ChildIdx] = TriangleID;
			TriangleParentData[ChildIdx] = ParentIdx;

			FIndex3i TriEdges;
			for (int32 Side = 0; Side < 3; ++Side)
			{
				const int32 RefX = Refs[Side];
				const int32 RefY = Refs[(Side + 1) % 3];
				const int32 VertX = TriVerts[Side];
				const int32 VertY = TriVerts[(Side + 1) % 3];

				// An edge along a parent side is the unsplit side or the piece between neighboring chain vertices, known without searching.
				// Valid patches never join non-neighboring vertices on one side.
				int32 EdgeID = InvalidID;
				bool bOriginalEdge = false;
				if (RefX < 3 && RefY < 3)
				{
					EdgeID = Sides[RefY == (RefX + 1) % 3 ? RefX : RefY];
					bOriginalEdge = true;
					checkSlow(Mesh->Edges[EdgeID].Vert.Contains(VertX) && Mesh->Edges[EdgeID].Vert.Contains(VertY));
				}
				else if (RefX < 3 || RefY < 3)
				{
					const int32 CornerRef = RefX < 3 ? RefX : RefY;
					const FNewVertexScratch& NewVertex = ScratchData[(RefX < 3 ? RefY : RefX) - 3];
					if (NewVertex.Edge != InvalidID && (NewVertex.Edge == Sides[CornerRef] || NewVertex.Edge == Sides[(CornerRef + 2) % 3]))
					{
						if (NewVertex.EndA == ParentVerts[CornerRef])
						{
							checkSlow(NewVertex.PrevVertex == InvalidID);
							EdgeID = NewVertex.PrevPiece;
							bOriginalEdge = !NewVertex.bOnSide;
						}
						else
						{
							checkSlow(NewVertex.NextVertex == InvalidID);
							EdgeID = NewVertex.NextPiece;
						}
					}
				}
				else
				{
					const FNewVertexScratch& NewX = ScratchData[RefX - 3];
					const FNewVertexScratch& NewY = ScratchData[RefY - 3];
					if (NewX.Edge != InvalidID && NewX.Edge == NewY.Edge)
					{
						checkSlow(NewX.NextVertex == RefY - 3 || NewY.NextVertex == RefX - 3);
						EdgeID = NewX.NextVertex == RefY - 3 ? NewX.NextPiece : NewY.NextPiece;
					}
				}

				if (EdgeID != InvalidID)
				{
					if (bOriginalEdge)
					{
						// Replace the parent in its own slot. The neighbor keeps its slot. No-op for the parent's first child.
						verifySlow(Mesh->ReplaceEdgeTriangle(EdgeID, ParentID, TriangleID) != -1);
					}
					else
					{
						FillEmptySlot(EdgeID, TriangleID);
					}
				}
				else
				{
					// Interior edge
					const int32 Edge = 3 * ChildIdx + Side;
					const int32 Partner = EdgePartnerData[Edge];
					if (Partner != InvalidID && Partner < Edge)
					{
						EdgeID = ChildEdgeIDData[Partner];
						FillEmptySlot(EdgeID, TriangleID);
					}
					else
					{
						EdgeID = Mesh->AddEdgeInternal(VertX, VertY, TriangleID);
					}
					ChildEdgeIDData[Edge] = EdgeID;
				}
				TriEdges[Side] = EdgeID;
			}
			Mesh->SetTriangleEdgesInternal(TriangleID, TriEdges.A, TriEdges.B, TriEdges.C);
		}
	}

	//
	// Update vertex reference counts, edge-vertex coordinates and the attributes
	//

	// Vertex reference counts: add each vertex's child uses, less one per parent corner
	for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
	{
		if (NewVertexUses[NewIdx] > 0)
		{
			Mesh->VertexRefCounts.Increment(Scratch[NewIdx].VertexID, (unsigned short)NewVertexUses[NewIdx]);
		}
	}
	for (int32 ParentIdx = 0; ParentIdx < NumParents; ++ParentIdx)
	{
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 Delta = CornerUses[3 * ParentIdx + Corner] - 1;
			const int32 VertexID = Info.ParentVertices[ParentIdx][Corner];
			if (Delta > 0)
			{
				Mesh->VertexRefCounts.Increment(VertexID, (unsigned short)Delta);
			}
			else if (Delta < 0)
			{
				Mesh->VertexRefCounts.Decrement(VertexID, (unsigned short)(-Delta));
			}
		}
	}

	// Edge-vertex coordinates within their first parent, for attribute blending
	for (int32 NewIdx = 0; NewIdx < NumNew; ++NewIdx)
	{
		FSpliceInfo::FNewVertexInfo& NewVertexInfo = Info.NewVertices[NewIdx];
		if (Scratch[NewIdx].Edge != InvalidID && NewVertexInfo.Parents.A != InvalidID)
		{
			const FIndex3i& FirstParent = Info.ParentVertices[NewVertexInfo.Parents.A];
			const double EdgeT = InPatch.NewVertices[NewIdx].EdgeT;
			NewVertexInfo.BaryCoords = FVector3d::Zero();
			NewVertexInfo.BaryCoords[FirstParent.IndexOf(NewVertexInfo.EdgeVertices.A)] = 1.0 - EdgeT;
			NewVertexInfo.BaryCoords[FirstParent.IndexOf(NewVertexInfo.EdgeVertices.B)] = EdgeT;
		}
	}

	if (Mesh->HasAttributes())
	{
		TransferAttributes(InPatch, Info);
	}

	Mesh->UpdateChangeStamps(true, true);
	return EMeshResult::Ok;
}

} // end namespace UE::Geometry
} // end namespace UE
