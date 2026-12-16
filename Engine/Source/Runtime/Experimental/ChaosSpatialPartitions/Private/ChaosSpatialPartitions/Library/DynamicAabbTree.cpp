// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosSpatialPartitions/Library/DynamicAabbTree.h"
#include "ChaosSpatialPartitions/Algorithms/AabbTreeAlgorithm.h"

namespace Chaos::SpatialPartition
{
	FDynamicAabbTree::FDynamicAabbTree(const FConfig& Config)
		: Config(Config)
	{
	}

	void FDynamicAabbTree::Insert(const FUserDataType& UserData, const FAABB3& Aabb, FSpatialHandle& OutHandle)
	{
		const FAABB3 ExpandedAabb = Expand(Aabb);
		Insert(UserData, Aabb, ExpandedAabb, OutHandle);
	}

	void FDynamicAabbTree::Insert(const FUserDataType& UserData, const FAABB3& Aabb, const FAABB3& ExpandedAabb, FSpatialHandle& OutHandle)
	{
		// Allocate and setup the leaf
		const int32 LeafIndex = AabbTreeAlgorithm::AllocateNode(Nodes, FreeListHeadIndex);
		FAabbTreeNode& Node = Nodes[LeafIndex];
		Node.Aabb = ExpandedAabb;
		Node.UserData = UserData;

		InsertLeaf(LeafIndex, true);

		OutHandle.SetValue(LeafIndex);
	}

	void FDynamicAabbTree::Update(const FUserDataType& UserData, const FAABB3& Aabb, FSpatialHandle& InOutHandle)
	{
		const FAABB3 ExpandedAabb = Expand(Aabb);
		Update(UserData, Aabb, ExpandedAabb, InOutHandle);
	}

	void FDynamicAabbTree::Update(const FUserDataType& UserData, const FAABB3& Aabb, const FAABB3& ExpandedAabb, FSpatialHandle& InOutHandle)
	{
		const int32 NodeIndex = (int32)InOutHandle.GetValue();
		if (!ValidateHandleIndex(NodeIndex))
		{
			InOutHandle.SetValue(INDEX_NONE);
			return;
		}

		// Always update the user data
		Nodes[NodeIndex].UserData = UserData;

		if (Nodes[NodeIndex].Aabb.Contains(Aabb))
		{
			return;
		}

		// The new aabb is not contained in the old one. We need to re-insert the object to build a good tree.
		// Note: It's slightly faster to use Insert/Remove Leaf vs. Insert/Remove since we don't re-allocate the leaf.
		RemoveLeaf(NodeIndex, true);

		Nodes[NodeIndex].Aabb = ExpandedAabb;

		InsertLeaf(NodeIndex, true);
	}

	void FDynamicAabbTree::Remove(FSpatialHandle& InOutHandle)
	{
		const int32 NodeIndex = (int32)InOutHandle.GetValue();
		InOutHandle.SetValue(INDEX_NONE);
		if (!ValidateHandleIndex(NodeIndex))
		{
			return;
		}

		RemoveLeaf(NodeIndex, Config.bRebalanceOnRemove);
		AabbTreeAlgorithm::DeallocateNode(Nodes, FreeListHeadIndex, NodeIndex);
	}

	void FDynamicAabbTree::Reset()
	{
		RootIndex = INDEX_NONE;
		FreeListHeadIndex = INDEX_NONE;
		Nodes.Reset();
		PriorityQueue.Reset();
	}

	bool FDynamicAabbTree::CheckNeedsUpdate(const FAABB3& Aabb, const FSpatialHandle& InHandle)
	{
		const int32 NodeIndex = (int32)InHandle.GetValue();
		if (!ValidateHandleIndex(NodeIndex))
		{
			return false;
		}

		const FAabbTreeNode& Node = Nodes[NodeIndex];
		return !Node.Aabb.Contains(Aabb);
	}

	EVisitResult FDynamicAabbTree::Overlap(FOverlapQueryRuntimeData& QueryData, FOverlapVisitor& Visitor) const
	{
		auto LeafCallback = [&QueryData, &Visitor](const int32 LeafIndex, const FAabbTreeNode& LeafNode) -> EVisitResult { return Visitor.Visit(LeafNode.UserData, QueryData); };
		return AabbTreeAlgorithm::Query(Nodes, RootIndex, QueryData, LeafCallback);
	}

	EVisitResult FDynamicAabbTree::Raycast(FRaycastQueryRuntimeData& QueryData, FRaycastVisitor& Visitor) const
	{
		auto LeafCallback = [&QueryData, &Visitor](const int32 LeafIndex, const FAabbTreeNode& LeafNode) -> EVisitResult { return Visitor.Visit(LeafNode.UserData, QueryData); };
		return AabbTreeAlgorithm::Query(Nodes, RootIndex, QueryData, LeafCallback);
	}

	EVisitResult FDynamicAabbTree::Sweep(FSweepQueryRuntimeData& QueryData, FSweepVisitor& Visitor) const
	{
		auto LeafCallback = [&QueryData, &Visitor](const int32 LeafIndex, const FAabbTreeNode& LeafNode) -> EVisitResult { return Visitor.Visit(LeafNode.UserData, QueryData); };
		return AabbTreeAlgorithm::Query(Nodes, RootIndex, QueryData, LeafCallback);
	}

	void FDynamicAabbTree::SelfQuery(FSelfQueryVisitor& Visitor) const
	{
		if (RootIndex == INDEX_NONE)
		{
			return;
		}

		// A self query is a tandem traversal of the two children of every internal node.
		// Explicit stacks are used instead of recursion so the depth isn't bounded by the call stack.
		// A child pair is only kept if it overlaps; when both do, one is pushed and the other is continued in place.
		struct FNodePair
		{
			int32 Node0Index;
			int32 Node1Index;
		};
		constexpr int32 MaxStackNumOnSystemStack = 255;
		TArray<int32, TSizedInlineAllocator<MaxStackNumOnSystemStack, 32>> NodeStack;
		TArray<FNodePair, TSizedInlineAllocator<MaxStackNumOnSystemStack, 32>> NodePairStack;

		// Walk every node. At each internal node, find the overlapping leaf pairs between its two children.
		NodeStack.Push(RootIndex);
		while (!NodeStack.IsEmpty())
		{
			const FAabbTreeNode& Node = Nodes[NodeStack.Pop(EAllowShrinking::No)];
			if (AabbTreeAlgorithm::IsLeaf(Node))
			{
				continue;
			}

			NodeStack.Push(Node.Right);
			NodeStack.Push(Node.Left);

			// Test the left subtree against the right subtree until every overlapping pair is done.
			// The tandem traversal tests pairs before continuing with them (see below), so the first pair is tested here.
			if (!Nodes[Node.Left].Aabb.Intersects(Nodes[Node.Right].Aabb))
			{
				continue;
			}

			// Tandem traversal of the two children.
			FNodePair Pair{ Node.Left, Node.Right };
			while (true)
			{
				const FAabbTreeNode& Node0 = Nodes[Pair.Node0Index];
				const FAabbTreeNode& Node1 = Nodes[Pair.Node1Index];
				const bool bIsNode0Leaf = AabbTreeAlgorithm::IsLeaf(Node0);
				const bool bIsNode1Leaf = AabbTreeAlgorithm::IsLeaf(Node1);
				// If we have two leaves then visit, otherwise split the nodes.
				if (bIsNode0Leaf && bIsNode1Leaf)
				{
					Visitor.Visit(Node0.UserData, Node1.UserData);
				}
				else
				{
					int32 SplitLeftIndex = INDEX_NONE;
					int32 SplitRightIndex = INDEX_NONE;
					int32 OtherIndex = INDEX_NONE;
					// If only one node is internal, split that one. If both are internal, decide which to split.
					if (bIsNode0Leaf)
					{
						SplitLeftIndex = Node1.Left;
						SplitRightIndex = Node1.Right;
						OtherIndex = Pair.Node0Index;
					}
					else if (bIsNode1Leaf)
					{
						SplitLeftIndex = Node0.Left;
						SplitRightIndex = Node0.Right;
						OtherIndex = Pair.Node1Index;
					}
					else
					{
						// Both nodes are internal. There's 3 choices: Split 0, Split 1, Split both.
						// Split the larger one (surface area heuristic). The larger surface area will cause more overlaps, so we want to reduce that quicker.
						const FReal Area0 = Node0.Aabb.GetArea();
						const FReal Area1 = Node1.Aabb.GetArea();
						if (Area0 > Area1)
						{
							SplitLeftIndex = Node0.Left;
							SplitRightIndex = Node0.Right;
							OtherIndex = Pair.Node1Index;
						}
						else
						{
							SplitLeftIndex = Node1.Left;
							SplitRightIndex = Node1.Right;
							OtherIndex = Pair.Node0Index;
						}
					}

					// This is the overlap test that would normally be at the top of the loop. Doing it here avoids pushing
					// pairs that don't overlap, and lets one overlapping pair continue in place instead of being pushed.
					const FAABB3& OtherAabb = Nodes[OtherIndex].Aabb;
					const bool bLeftOverlaps = Nodes[SplitLeftIndex].Aabb.Intersects(OtherAabb);
					const bool bRightOverlaps = Nodes[SplitRightIndex].Aabb.Intersects(OtherAabb);
					if (bLeftOverlaps && bRightOverlaps)
					{
						NodePairStack.Push(FNodePair{ SplitRightIndex, OtherIndex });
						Pair = FNodePair{ SplitLeftIndex, OtherIndex };
						continue;
					}
					else if (bLeftOverlaps)
					{
						Pair = FNodePair{ SplitLeftIndex, OtherIndex };
						continue;
					}
					else if (bRightOverlaps)
					{
						Pair = FNodePair{ SplitRightIndex, OtherIndex };
						continue;
					}
				}

				// If no pairs are pending, the subtree test is done, so go back to walking the nodes. Otherwise continue with a pending pair.
				if (NodePairStack.IsEmpty())
				{
					break;
				}
				Pair = NodePairStack.Pop(EAllowShrinking::No);
			}
		}
	}

	void FDynamicAabbTree::Dump(TArray<FAabbTreeNode>& OutData, int32& OutRootIndex) const
	{
		OutData = Nodes;
		OutRootIndex = RootIndex;
	}

	FAABB3 FDynamicAabbTree::Expand(const FAABB3& Aabb) const
	{
		FAABB3 ExpandedAabb = Aabb;
		ExpandedAabb.Thicken(Config.PaddingFactor);
		return ExpandedAabb;
	}

	void FDynamicAabbTree::InsertLeaf(int32 LeafIndex, bool bDoRotation)
	{
		// No Root, just set the root and return.
		if (RootIndex == INDEX_NONE)
		{
			RootIndex = LeafIndex;
			return;
		}

		const int32 InternalNodeIndex = AabbTreeAlgorithm::AllocateNode(Nodes, FreeListHeadIndex);
		FAabbTreeNode& InternalNode = Nodes[InternalNodeIndex];
		FAabbTreeNode& LeafNode = Nodes[LeafIndex];
		const FAABB3& LeafAabb = LeafNode.Aabb;

		int32 SiblingIndex = INDEX_NONE;
		if (Config.SearchAlgorithm == FConfig::ESearchAlgorithm::BranchAndBound)
		{
			SiblingIndex = AabbTreeAlgorithm::FindBestSiblingBranchAndBound(Nodes, RootIndex, LeafAabb, PriorityQueue);
		}
		else
		{
			SiblingIndex = AabbTreeAlgorithm::FindBestSiblingAdvancedGreedySAH(Nodes, RootIndex, LeafAabb);
		}
		FAabbTreeNode& SiblingNode = Nodes[SiblingIndex];
		const int32 OldParentIndex = SiblingNode.Parent;

		// Fixup the tree structure
		InternalNode.Parent = OldParentIndex;
		InternalNode.Left = SiblingIndex;
		InternalNode.Right = LeafIndex;
		LeafNode.Parent = InternalNodeIndex;
		SiblingNode.Parent = InternalNodeIndex;

		// Fixup the aabbs
		InternalNode.Aabb = AabbTreeAlgorithm::Union(SiblingNode.Aabb, LeafAabb);

		// There's two cases to consider:
		// 1. The old sibling had a parent
		//	- We have to update that parent to point at the new internal node.
		// 2. The old sibling was the root
		//	- We have to update the root index.
		const int32 GrandParentIndex = InternalNode.Parent;
		if (GrandParentIndex != INDEX_NONE)
		{
			FAabbTreeNode& GrandParent = Nodes[GrandParentIndex];
			int32& OldSiblingRef = AabbTreeAlgorithm::GetIndexRef(GrandParent, SiblingIndex);
			OldSiblingRef = InternalNodeIndex;
		}
		else
		{
			RootIndex = InternalNodeIndex;
		}

		// TODO: This can probably start with the grand parent or the union above could be removed
		AabbTreeAlgorithm::RecomputeAncestorAabbsAndRotate(Nodes, InternalNodeIndex, bDoRotation);
	}

	void FDynamicAabbTree::RemoveLeaf(int32 LeafIndex, bool bDoRotation)
	{
		// We're removing the root, just set the root index and return.
		if (LeafIndex == RootIndex)
		{
			RootIndex = INDEX_NONE;
			return;
		}

		const FAabbTreeNode& LeafNode = Nodes[LeafIndex];
		const int32 ParentIndex = LeafNode.Parent;
		FAabbTreeNode& Parent = Nodes[ParentIndex];
		const int32 SiblingIndex = AabbTreeAlgorithm::GetSiblingRef(Parent, LeafIndex);
		FAabbTreeNode& Sibling = Nodes[SiblingIndex];
		const int32 GrandParentIndex = Parent.Parent;

		// We know the tree is at least height 2. We're always going to free two nodes (the leaf and its parent), so there's two cases to consider:
		// 1. The parent is not the root:
		//	- We have to hook up the old sibling with the grand parent node.
		// 2. The parent is the root:
		//	- Simply promote the old sibling to be the root.
		if (GrandParentIndex != INDEX_NONE)
		{
			FAabbTreeNode& GrandParent = Nodes[GrandParentIndex];
			int32& OldParentIndex = AabbTreeAlgorithm::GetIndexRef(GrandParent, ParentIndex);
			OldParentIndex = SiblingIndex;
			Sibling.Parent = GrandParentIndex;

			AabbTreeAlgorithm::RecomputeAncestorAabbsAndRotate(Nodes, GrandParentIndex, bDoRotation);
		}
		else
		{
			RootIndex = SiblingIndex;
			Sibling.Parent = INDEX_NONE;
		}

		AabbTreeAlgorithm::DeallocateNode(Nodes, FreeListHeadIndex, ParentIndex);
	}

	bool FDynamicAabbTree::ValidateHandleIndex(const int32 NodeIndex) const
	{
		const bool bIsValidIndex = Nodes.IsValidIndex(NodeIndex);
		const bool bIsFreed = bIsValidIndex && AabbTreeAlgorithm::IsFreed(Nodes[NodeIndex]);
		const bool bIsLeaf = bIsValidIndex && AabbTreeAlgorithm::IsLeaf(Nodes[NodeIndex]);
		return ensureMsgf(bIsValidIndex && !bIsFreed && bIsLeaf, TEXT("FDynamicAabbTree: bad handle. Index(%d), ValidIndex(%d), Freed(%d), Leaf(%d), NumNodes(%d)"), NodeIndex, bIsValidIndex, bIsFreed, bIsLeaf, Nodes.Num());
	}
} // namespace Chaos::SpatialPartition
