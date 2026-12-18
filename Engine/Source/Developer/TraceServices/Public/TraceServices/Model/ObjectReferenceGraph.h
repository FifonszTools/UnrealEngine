// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"

namespace TraceServices
{

class IObjectSnapshot;

/**
 * The strong reference graph of a snapshot traced with references (the IncludeReferences option), as garbage collection
 * sees it in a cooked game: the traced references plus each object's Class and Outer, the FGCObjects as external
 * referencers, the roots from the GC infos, and clusters that are kept or freed as a unit. Permanent objects are always
 * alive and stay out of the graph, as garbage collection never traverses them. An editor also keeps RF_Standalone
 * objects and external packages alive, which the graph doesn't model (IsLivenessSupported).
 *
 * Nodes [0, GetNumObjectNodes()) are object ids; the external referencers follow. The constructor copies what the graph
 * needs from the snapshot and never reads it again. The graph doesn't change after construction, so it can be read from
 * several threads.
 */
class FObjectReferenceGraph
{
public:
	static constexpr uint32 InvalidNode = uint32(-1);

	/** Labels of the edges the graph adds itself, outside the snapshot's label ids. */
	static constexpr uint16 ClassLabel = 0xFFFF;
	static constexpr uint16 OuterLabel = 0xFFFE;
	static constexpr uint16 ClusterLabel = 0xFFFD;

	struct FLink
	{
		uint32 NodeId = InvalidNode;
		uint16 LabelId = 0;
	};

	TRACESERVICES_API explicit FObjectReferenceGraph(const IObjectSnapshot& Snapshot);

	uint32 GetNumNodes() const { return NumNodes; }
	uint32 GetNumObjectNodes() const { return NumObjectNodes; }
	int32 GetNumEdges() const { return OutTargets.Num(); }
	uint32 GetNumRoots() const { return NumRoots; }

	bool IsExternalReferencerNode(uint32 NodeId) const { return NodeId >= NumObjectNodes && NodeId < NumNodes; }
	TRACESERVICES_API uint32 GetExternalReferencerId(uint32 NodeId) const;
	bool IsPermanent(uint32 NodeId) const { return NodeId < NumPermanentObjects; }
	/** Whether the node is an object of the snapshot, permanent or not. */
	bool IsObject(uint32 NodeId) const { return NodeId < NumObjectNodes && (InGraph[NodeId] || PermanentObjects[NodeId]); }
	bool IsInGraph(uint32 NodeId) const { return NodeId < NumNodes && InGraph[NodeId]; }
	bool IsRoot(uint32 NodeId) const { return NodeId < NumNodes && Roots[NodeId]; }
	/** The root of the node's cluster, or InvalidNode. */
	uint32 GetClusterRoot(uint32 NodeId) const { return NodeId < NumObjectNodes ? ClusterRoots[NodeId] : InvalidNode; }
	TRACESERVICES_API TConstArrayView<uint32> GetClusterMembers(uint32 ClusterRootNode) const;
	uint64 GetSystemMemoryBytes(uint32 NodeId) const { return NodeId < NumObjectNodes ? SystemBytes[NodeId] : 0; }
	uint64 GetVideoMemoryBytes(uint32 NodeId) const { return NodeId < NumObjectNodes ? VideoBytes[NodeId] : 0; }

	/**
	 * Marks the nodes reachable from the roots without entering ExcludedNodes, which may be null. Permanent objects are
	 * marked as well, being always alive. Reaching any object of a cluster reaches the rest of it, its excluded objects
	 * aside. A cluster whose root is excluded doesn't hold together, as garbage collection dissolves a cluster whose root
	 * is garbage: its members are reached only through their own references.
	 */
	TRACESERVICES_API void ComputeReachable(TBitArray<>& OutReachable, const TBitArray<>* ExcludedNodes = nullptr) const;

	/** A shortest chain from a root to NodeId, root first; each link's label names its reference to the next link. */
	TRACESERVICES_API bool FindRootChain(uint32 NodeId, TArray<FLink>& OutChain) const;

	TRACESERVICES_API void GetReferencers(uint32 NodeId, TArray<FLink>& OutReferencers) const;
	TRACESERVICES_API void GetReferences(uint32 NodeId, TArray<FLink>& OutReferences) const;

	/**
	 * The exclusive memory each node retains: what would be freed if only that node went away, from the dominator tree
	 * of the reachable graph with each cluster merged into its root. A cluster's total is on its root, and its other
	 * objects get 0. Objects referenced from several places are retained by their nearest common dominator.
	 * OutImmediateDominators, if given, gets each node's immediate dominator (InvalidNode for roots and unreachable nodes).
	 */
	TRACESERVICES_API void ComputeRetainedSizes(TArray<uint64>& OutSystemBytes, TArray<uint64>& OutVideoBytes, TArray<uint32>* OutImmediateDominators = nullptr) const;

private:
	uint32 GetRepresentative(uint32 NodeId) const;
	void Reach(uint32 NodeId, TBitArray<>& Reached, TArray<uint32>& Queue, const TBitArray<>* ExcludedNodes) const;
	void BuildRootTree();

	uint32 NumObjectNodes = 0;
	uint32 NumNodes = 0;
	uint32 NumPermanentObjects = 0;
	uint32 NumRoots = 0;

	// Compressed adjacency lists. Node N's edges are [Offsets[N], Offsets[N + 1]).
	TArray<int32> OutOffsets;
	TArray<uint32> OutTargets;
	TArray<uint16> OutLabels;
	TArray<int32> InOffsets;
	TArray<uint32> InSources;
	TArray<uint16> InLabels;

	TArray<uint32> ClusterRoots; // per object node
	TArray<uint32> ClusterMemberOffsets; // per object node, members of the cluster rooted at it
	TArray<uint32> ClusterMembers;

	// Exclusive sizes per object node.
	TArray<uint64> SystemBytes;
	TArray<uint64> VideoBytes;

	// A breadth-first search tree from the roots: each reached node's parent and the label of the parent's reference.
	TArray<uint32> RootTreeParents;
	TArray<uint16> RootTreeLabels;

	TBitArray<> InGraph;
	TBitArray<> Roots;
	TBitArray<> PermanentObjects;
};

} // namespace TraceServices
