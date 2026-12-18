// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/Unique.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "IO/IoContainerHeader.h"
#include "IO/PackageId.h"
#include "IVerseAssetUsageGraph.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"
#include "VerseAssetUsageIndex.h"

namespace UE::Verse::IoStore
{

using namespace UE::VersePackage;

/**
 * Bytes the IO Store container header (FIoContainerHeaderRefOnlyPackages) spends on each IO node: its ID, the view of
 * its list of references, and its ID once more in the table of referenced packages, which references to it index into.
 */
inline constexpr int32 RefOnlyPackageBytes = sizeof(FPackageId) + sizeof(FFilePackageStoreEntrySoftReferences)
	+ sizeof(FPackageId);

/** Bytes the container header spends on each reference from an IO node: an index into the referenced packages. */
inline constexpr int32 SoftReferenceBytes = sizeof(uint32);

/**
 * The most references (asset packages + imports, see NumOwnReferences) that a package-private node can have and still
 * be inlined into its callers instead of becoming an IO node.  Every caller gets a copy of an inlined node's
 * references, so beyond some size it is cheaper to keep the node.
 *
 * For a node with N references and C callers, the container header spends
 *   kept:    RefOnlyPackageBytes + (N + C) * SoftReferenceBytes  - its entry, its N references, one to it per caller
 *   inlined: C * N * SoftReferenceBytes                          - a copy of its N references in each caller
 * With one caller, inlining always costs less.  With two, the costs are equal at
 * RefOnlyPackageBytes / SoftReferenceBytes + 2 references.  Each further caller lowers that point, but callers are not
 * counted here, so the two-caller figure is halved as a rough allowance for more.
 */
inline constexpr int32 MaxInlinedReferences = (RefOnlyPackageBytes / SoftReferenceBytes + 2) / 2;

/**
 * How many references the node itself would give an IO node: one per distinct asset package it uses, plus one per
 * import.  Its calls are not counted.
 */
inline int32 NumOwnReferences(const IAssetUsageGraph& UsageGraph, FAssetUsageNodeIndex Node)
{
	int32 Num = UsageGraph.GetImports(Node).Num();

	// The node's paths are sorted, so each asset package's paths are adjacent: comparing with the previous package is
	// enough to count each one once.
	FName LastAssetPackage;
	for (const FSoftObjectPathIndex Asset : UsageGraph.GetAssets(Node))
	{
		const FName AssetPackage = UsageGraph.GetSoftObjectPath(Asset).GetLongPackageFName();
		if (!AssetPackage.IsNone() && AssetPackage != LastAssetPackage)
		{
			LastAssetPackage = AssetPackage;
			++Num;
		}
	}
	return Num;
}

/**
 * Whether the usage-node should be dropped or inlined into whatever calls it instead of pupating into an IO node:
 * - package-private
 * - has at most MaxInlinedReferences asset packages + imports
 */
inline bool IsCullable(const IAssetUsageGraph& UsageGraph, FAssetUsageNodeIndex Node)
{
	return UsageGraph.IsPackagePrivate(Node) && NumOwnReferences(UsageGraph, Node) <= MaxInlinedReferences;
}

/**
 * For each class node that is a key of InOutMembersByClass, appends to its value the class's members that its node
 * does not link and that become IO nodes, ascending: its non-overriding member functions
 * (FAssetUsageVisitor::TryPushUsageNode), less the IsCullable ones.  One pass over the graph, however many classes.
 *
 * A cooked asset can call these without the compiler recording it, e.g. through a Sequencer event, so an asset that
 * references the class has to reference them too.
 */
inline void FindUnlinkedClassMembers(
	const IAssetUsageGraph& UsageGraph,
	TMap<FAssetUsageNodeIndex, TArray<FAssetUsageNodeIndex>>& InOutMembersByClass)
{
	for (const FAssetUsageNodeIndex Node : UsageGraph.GetNodeIndices())
	{
		// Empty for a module-level node, and a class's own path for the class and its members.
		const uLang::CUTF8String& ParentClass = UsageGraph.GetParentClass(Node);
		if (ParentClass.IsEmpty())
		{
			continue;
		}

		const FAssetUsageNodeIndex Class = UsageGraph.FindNode(ParentClass);
		TArray<FAssetUsageNodeIndex>* UnlinkedMembers = Class != Node ? InOutMembersByClass.Find(Class) : nullptr;
		if (UnlinkedMembers && !UsageGraph.GetCalls(Class).Contains(Node) && !IsCullable(UsageGraph, Node))
		{
			UnlinkedMembers->Add(Node);
		}
	}
}

/**
 * What a node references, as indices into its Verse package's asset-usage tables.  Each list is sorted and has no
 * duplicates.
 */
struct FUsageReferences
{
	TArray<FSoftObjectPathIndex> Assets;
	TArray<FAssetUsageNodeIndex> Calls;
	TArray<FAssetUsageImportIndex> Imports;

	void Append(const FUsageReferences& Other)
	{
		Assets.Append(Other.Assets);
		Calls.Append(Other.Calls);
		Imports.Append(Other.Imports);
	}

	void SortAndDedupe()
	{
		Assets.Sort();
		Calls.Sort();
		Imports.Sort();
		Assets.SetNum(Algo::Unique(Assets), EAllowShrinking::No);
		Calls.SetNum(Algo::Unique(Calls), EAllowShrinking::No);
		Imports.SetNum(Algo::Unique(Imports), EAllowShrinking::No);
	}

	void Reset()
	{
		Assets.Reset();
		Calls.Reset();
		Imports.Reset();
	}
};

/**
 * Culls or inlines private nodes to reduce unnecessary graph complexity.
 *
 * !IsCullable nodes are kept (become IO nodes).  A cullable node is inlined into whatever calls it.
 * 
 * A<kept> -> B<cullable>{import foo} -> C<kept> -> D<cullable> becomes A{import foo} -> C
 *
 * Multi-node collapses are worked out once and reused, instead of figuring them out redundantly per caller.  2 or more
 * cullable nodes can form a cycle; when this happens, calling any of them will inline the same collapsed set of
 * dependencies (a non-cyclic chain like A->B->C<-D inlines only C into D, but inlines both C and B into A).
 */
class FCollapsedReferences
{
public:
	explicit FCollapsedReferences(const IAssetUsageGraph& InUsageGraph)
		: UsageGraph(InUsageGraph)
		, Kept(false, InUsageGraph.NumNodes())
		, Searched(InUsageGraph.NumNodes())
	{
		for (const FAssetUsageNodeIndex Node : UsageGraph.GetNodeIndices())
		{
			Kept[Node] = !IsCullable(UsageGraph, Node);
		}
	}

	const TIndexedBitArray<FAssetUsageNodeIndex>& GetKeptNodes() const
	{
		return Kept;
	}

	/**
	 * KeptNode's IO dependencies (own and inlined imports + assets + calls).  Valid until this function called again.
	 */
	const FUsageReferences& GetReferences(FAssetUsageNodeIndex KeptNode)
	{
		// Find the cycles, and so the contributions, of the cullable callees that no earlier call has needed.
		for (const FAssetUsageNodeIndex Callee : UsageGraph.GetCalls(KeptNode))
		{
			if (!Kept[Callee] && !Searched[Callee].IsReached())
			{
				FindCycles(Callee);
			}
		}

		KeptReferences.Reset();
		Collapse(MakeArrayView(&KeptNode, 1), INDEX_NONE, KeptReferences);

		// Drop inlined calls that result in self-reference 
		KeptReferences.Calls.RemoveSingle(KeptNode);
		return KeptReferences;
	}

private:
	/** What the search for cycles (FindCycles) knows about a cullable node. */
	struct FSearchedNode
	{
		/** When the search first reached the node, counting from 1, or 0 if it has not. */
		int32 TarjanIndex = 0;

		/**
		 * The lowest TarjanIndex among the nodes awaiting their cycle designation that this node is known to reach
		 * through calls.  Once all of the node's calls are followed, this is still its own TarjanIndex only if it was
		 * the first-reached member of its cycle.
		 */
		int32 TarjanLowlink = 0;

		/**
		 * The node's cycle, as an index into CycleContributions, once every member of that cycle is known; INDEX_NONE
		 * until then.
		 */
		int32 Cycle = INDEX_NONE;

		bool IsReached() const
		{
			return TarjanIndex != 0;
		}
	};

	/**
	 * A node on the search's path, and how many of its calls have been followed so far.  The search keeps its path in
	 * an array instead of recursing to prevent the possibility of stack overflow (which would only ever happen from
	 * malicious Verse code that intends to break the system by doing absurd things).
	 */
	struct FSearchStep
	{
		FAssetUsageNodeIndex Node;
		int32 NumCallsFollowed = 0;
	};

	/**
	 * Detects cycles among the cullable nodes that can be reached from Root, giving each cycle a unique ID (an index 
	 * into CycleContributions), and working out what it contributes to its callers.
	 * 
	 * Precondition: Root is cullable and has not been reached by an earlier search.
	 *
	 * This is Tarjan's strongly-connected-components algorithm: a depth-first search that finishes a cycle only after
	 * every cycle it calls into.
	 */
	void FindCycles(FAssetUsageNodeIndex Root)
	{
		check(!Kept[Root] && !Searched[Root].IsReached());

		// Numbers Node and makes it the end of the path, so that its calls are followed next.
		auto Reach = [this](FAssetUsageNodeIndex Node)
		{
			FSearchedNode& Reached = Searched[Node];
			Reached.TarjanIndex = Reached.TarjanLowlink = ++NumReached;
			NodesAwaitingCycle.Add(Node);
			Steps.Add({ Node });
		};

		Reach(Root);
		while (!Steps.IsEmpty())
		{
			FSearchStep& Step = Steps.Last();
			const FAssetUsageNodeIndex Node = Step.Node;
			FSearchedNode& NodeSearch = Searched[Node];

			// Follow the next of Node's calls...
			const TConstArrayView<FAssetUsageNodeIndex> Calls = UsageGraph.GetCalls(Node);
			if (Step.NumCallsFollowed < Calls.Num())
			{
				const FAssetUsageNodeIndex Callee = Calls[Step.NumCallsFollowed++];
				if (Kept[Callee])
				{
					// Not inlined, so in no cycle.
					continue;
				}

				const FSearchedNode& CalleeSearch = Searched[Callee];
				if (!CalleeSearch.IsReached())
				{
					Reach(Callee);
				}
				else if (CalleeSearch.Cycle == INDEX_NONE)
				{
					// Callee was reached earlier and still awaits its cycle, which means it leads to Node.  Node calls
					// it, so the two are in the same cycle.
					NodeSearch.TarjanLowlink = FMath::Min(NodeSearch.TarjanLowlink, CalleeSearch.TarjanIndex);
				}
				// Otherwise Callee's cycle is finished, and Collect adds its contribution.
				continue;
			}

			// ...or, once none are left, step back to the node that called Node, which leads wherever Node does.
			Steps.Pop(EAllowShrinking::No);
			if (!Steps.IsEmpty())
			{
				FSearchedNode& CallerSearch = Searched[Steps.Last().Node];
				CallerSearch.TarjanLowlink = FMath::Min(CallerSearch.TarjanLowlink, NodeSearch.TarjanLowlink);
			}

			// If Node leads to no node reached before it, it is the first-reached member of a cycle, whose other
			// members are the nodes reached after it that still await their cycle.
			if (NodeSearch.TarjanLowlink == NodeSearch.TarjanIndex)
			{
				const int32 Cycle = CycleContributions.Num();
				int32 FirstMember = NodesAwaitingCycle.Num();
				do
				{
					--FirstMember;
					Searched[NodesAwaitingCycle[FirstMember]].Cycle = Cycle;
				}
				while (NodesAwaitingCycle[FirstMember] != Node);

				// Every cycle that this one calls into is finished, so its contribution can be worked out now.
				FUsageReferences Contribution;
				Collapse(
					TConstArrayView<FAssetUsageNodeIndex>(NodesAwaitingCycle).RightChop(FirstMember), Cycle, Contribution);
				CycleContributions.Add(MoveTemp(Contribution));
				NodesAwaitingCycle.SetNum(FirstMember, EAllowShrinking::No);
			}
		}
	}

	/**
	 * Fills Out with the union of the post-inline dependencies of Nodes, which must all be finished.  Nodes are either
	 * the members of OwnCycle (whose calls to one another add nothing), or a single kept node w/ OwnCycle = INDEX_NONE.
	 */
	void Collapse(TConstArrayView<FAssetUsageNodeIndex> Nodes, int32 OwnCycle, FUsageReferences& Out)
	{
		CalledCycles.Reset();
		for (const FAssetUsageNodeIndex Node : Nodes)
		{
			Out.Assets.Append(UsageGraph.GetAssets(Node));
			Out.Imports.Append(UsageGraph.GetImports(Node));
			for (const FAssetUsageNodeIndex Callee : UsageGraph.GetCalls(Node))
			{
				if (Kept[Callee])
				{
					Out.Calls.Add(Callee);
				}
				else if (const int32 CalleeCycle = Searched[Callee].Cycle; CalleeCycle != OwnCycle)
				{
					check(CalleeCycle != INDEX_NONE);
					CalledCycles.Add(CalleeCycle);
				}
			}
		}

		CalledCycles.Sort();
		CalledCycles.SetNum(Algo::Unique(CalledCycles), EAllowShrinking::No);
		for (const int32 CalledCycle : CalledCycles)
		{
			Out.Append(CycleContributions[CalledCycle]);
		}
		Out.SortAndDedupe();
	}

	const IAssetUsageGraph& UsageGraph;

	/** Set for the nodes that become IO nodes: those that are not IsCullable. */
	TIndexedBitArray<FAssetUsageNodeIndex> Kept;

	/** What the search for cycles knows about each node.  Only cullable nodes are ever searched. */
	TIndexedArray<FAssetUsageNodeIndex, FSearchedNode> Searched;

	/** How many nodes the searches have reached so far, which numbers them (FSearchedNode::Order). */
	int32 NumReached = 0;

	/** The search's path: the chain of calls from its Root to the node whose calls are being followed. */
	TArray<FSearchStep> Steps;

	/**
	 * Reached nodes whose cycle is not finished yet, in the order they were reached.  The members of the next cycle to
	 * finish are always at the end.  (Tarjan's stack.)
	 */
	TArray<FAssetUsageNodeIndex> NodesAwaitingCycle;

	/** What each finished cycle contributes to whatever calls into it, indexed by FSearchedNode::Cycle. */
	TArray<FUsageReferences> CycleContributions;

	/** Scratch for Collect: the cycles that the nodes being collected call into. */
	TArray<int32> CalledCycles;

	/** What GetReferences returns. */
	FUsageReferences KeptReferences;
};

} // namespace UE::Verse::IoStore
