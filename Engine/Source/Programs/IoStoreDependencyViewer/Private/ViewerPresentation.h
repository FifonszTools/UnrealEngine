// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AssetGraph.h"
#include "Containers/BitArray.h"
#include "Templates/Function.h"
#include "IoStoreLoader.h"

/**
 * Presentation decisions for the viewer UI, deliberately outside Slate.
 *
 * These were static members of SIoStoreDependencyViewer. None of them touched a widget, but
 * living inside one meant no harness could reach them: the program has unit suites for the
 * loader, the asset collection and crypto, and had none for any UI decision. Both UI bugs found
 * in the CL 58687432 review were in glue like this. -TestViewModelUnit covers what is here.
 */
namespace IoStoreViewer
{
	/** What the graph panel is currently showing. */
	enum class EGraphViewMode
	{
		SelectedAssetDependencies,
		AllAssets,
		ContainerDependencies
	};

	/** What has to be rebuilt after the container-variant preference changes. */
	enum class EVariantRefresh
	{
		/** Nothing: the current view resolves no dependency edges through the preference. */
		None,
		/** The info panel and the selected asset's graph. */
		SelectedAsset,
		/** The whole graph, which draws without a selection. */
		WholeGraph
	};

	/**
	 * Name to show for an asset, preferring the canonical variant's name when this asset's own
	 * is a placeholder.
	 *
	 * Graph may be null, in which case the asset's own name is returned unresolved. Locking is
	 * the graph's own business -- see IAssetGraph.
	 *
	 * @return the canonical variant's file name if this asset's is a placeholder and a
	 *         non-placeholder canonical exists; otherwise this asset's own name; empty if the
	 *         asset is invalid.
	 */
	FString GetDisplayFileName(
		const TSharedPtr<FIoStoreAssetInfo>& AssetInfo,
		const IAssetGraph* Graph);

	/**
	 * Line thickness for a pak-to-pak edge carrying this many asset references.
	 *
	 * Logarithmic because the real spread makes linear useless: edge weights run from single
	 * digits to hundreds of thousands, so a linear scale draws all but the heaviest few as
	 * invisible hairlines. Log keeps a 1-reference edge visible and the heaviest merely thick
	 * rather than a filled rectangle.
	 *
	 * @return MinContainerEdgeThickness for 0 or fewer, rising to MaxContainerEdgeThickness.
	 */
	float ContainerEdgeThickness(int32 Crossings);

	inline constexpr float MinContainerEdgeThickness = 1.0f;
	inline constexpr float MaxContainerEdgeThickness = 9.0f;

	/**
	 * How far outside the visible rect a curved edge can still show, at this zoom.
	 *
	 * An edge is culled as the straight segment between its endpoints, but the spline bows away
	 * from that chord, so the margin has to cover the bulge or a long curve is dropped with its
	 * middle on screen. The bow is capped at SplineBowCapPixels * zoom and a cubic reaches
	 * SplineBowReach of its control offset, hence the product. The cull tests the centreline, so
	 * half the widest stroke and Slate's antialiasing filter are added on top. Slate sizes strokes
	 * in screen pixels, so that part is divided by the layout scale.
	 *
	 * @param LayoutScale the paint geometry's accumulated layout scale.
	 * @return at least MinCullMarginPixels, so a small zoom still tolerates labels and arrowheads.
	 */
	float SplineCullMargin(float ZoomLevel, float LayoutScale = 1.0f);

	inline constexpr float MinCullMarginPixels = 256.0f;
	inline constexpr float SplineBowCapPixels = 260.0f;

	/** How far DrawConnection pulls each cubic handle from its endpoint toward the control point. */
	inline constexpr float SplineControlPull = 0.6f;

	// Derived, not chosen: a cubic's midpoint lands 3/4 of the control pull off the chord, so the
	// reach and DrawConnection's handles cannot drift apart.
	inline constexpr float SplineBowReach = 0.75f * SplineControlPull;

	/** Screen pixels Slate's line batcher adds to each side of a stroke to antialias it (FilterRadius in ElementBatcher.cpp). */
	inline constexpr float StrokeFilterPixels = 1.0f;

	/**
	 * Whether an axis-aligned box overlaps the visible rectangle, so a caller can skip work for
	 * what is off screen.
	 *
	 * Draw-element emission has to be bounded by what is on screen rather than by graph size: a
	 * node's outline alone costs ~37 KB of render data against ~2 KB for its box, which at
	 * millions of nodes exhausts memory before a frame finishes. The walk that tests them is
	 * still linear in the graph; it is the emission that had to stop.
	 *
	 * Takes plain coordinates rather than Slate types so it stays testable without a window.
	 * Touching edges count as visible; an empty or inverted visible rect hides everything.
	 *
	 * @param Expand grows the visible rect on all sides, so partly-visible content and anything
	 *        drawn slightly outside a box (labels, arrowheads) is not clipped early.
	 */
	bool IsBoxVisible(
		float BoxLeft, float BoxTop, float BoxRight, float BoxBottom,
		float ViewLeft, float ViewTop, float ViewRight, float ViewBottom,
		float Expand = 0.0f);

	/**
	 * Whether a line segment passes through the visible rectangle grown by Expand.
	 *
	 * Exact, unlike testing the segment's bounding box: at build scale most edges join two
	 * off-screen nodes, and a long diagonal's box covers the view while the line misses it, which
	 * kept hundreds of thousands of invisible edges per frame.
	 *
	 * Same conventions as IsBoxVisible: touching counts as visible, endpoints may be in either
	 * order, and an empty or inverted visible rect hides everything.
	 */
	bool IsSegmentVisible(
		float StartX, float StartY, float EndX, float EndY,
		float ViewLeft, float ViewTop, float ViewRight, float ViewBottom,
		float Expand = 0.0f);

	/**
	 * Tint for an asset's container variant. Matches the graph panel's node colours so the tree
	 * and the lists read as one scheme.
	 *
	 * @return neutral grey for an invalid asset, otherwise the on-demand or resident tint.
	 */
	FLinearColor GetContainerVariantColor(const TSharedPtr<FIoStoreAssetInfo>& AssetInfo);

	/** Fill for a graph node the regex search matched, in every view. */
	inline constexpr FLinearColor SearchMatchNodeColor = FLinearColor(0.0f, 0.4f, 0.9f);

	/**
	 * Fill for a container node in the container view.
	 *
	 * The unmatched fill is a dark neutral: it has to differ from SearchMatchNodeColor in
	 * brightness, not only hue, or a search hit cannot be seen in greyscale.
	 */
	FLinearColor GetContainerNodeColor(bool bSearchMatch);

	/**
	 * What to rebuild when the container-variant preference changes.
	 *
	 * The dependency and referencer lists resolve every row through the preference, so they
	 * cannot just be redrawn. AllAssets draws without a selection and still resolves edges
	 * through it, so it rebuilds too -- otherwise changing "Follow:" does nothing in the mode
	 * showing the most edges.
	 *
	 * ContainerDependencies is the exception: its graph collapses a .utoc and its twin into one
	 * node and resolves dependencies without the preference, so the preference provably cannot
	 * change the result and a rebuild there is a multi-second no-op.
	 *
	 * @return SelectedAsset whenever there is a selection; WholeGraph for AllAssets with nothing
	 *         selected; None for SelectedAssetDependencies with no selection, where there is
	 *         nothing on screen to rebuild, and for ContainerDependencies, where a rebuild could
	 *         not change anything.
	 */
	EVariantRefresh DecideVariantRefresh(bool bHasSelection, EGraphViewMode ViewMode);

	/**
	 * Text for the banner the viewer shows over a load that did not read every container.
	 *
	 * The asset list and graph look the same whether they hold a whole build or part of one: a
	 * Main build whose 105 .utoc files were all rejected as a newer TOC version still filled the
	 * view from its 69 .uondemandtoc files, and only the log said so. This is the on-screen half.
	 *
	 * Reasons are listed most containers first and capped at MaxPartialLoadBannerReasons; the
	 * rest are counted, not dropped silently, and the log has them all. Each reason is cut to
	 * MaxPartialLoadBannerReasonLength characters so a long one cannot push the graph off screen.
	 *
	 * @return empty when Stats.IsComplete(); otherwise a first line naming the failed and
	 *         attempted counts (or that the load did not finish), then one line per reason.
	 */
	FString DescribePartialLoad(const FContainerLoadStats& Stats);

	inline constexpr int32 MaxPartialLoadBannerReasons = 3;
	inline constexpr int32 MaxPartialLoadBannerReasonLength = 200;

	/**
	 * One kind of edge, as indices into the node array that owns the nodes, so a per-frame walk
	 * can reach an endpoint without pinning a weak pointer.
	 *
	 * Targets[Offsets[N] + I] is edge I of node N, in the order of that node's edge array, so a
	 * parallel per-edge array (such as a count) can still be indexed by I. INDEX_NONE marks an
	 * edge whose target is gone or is not in the array. An invalid node has an empty range.
	 */
	struct FEdgeIndexCache
	{
		TArray<int32> Targets;
		/** Nodes.Num() + 1 entries once built. */
		TArray<int32> Offsets;

		bool IsBuiltFor(int32 NodeCount) const { return Offsets.Num() == NodeCount + 1; }
	};

	/** Index of each valid node by address, shared by every BuildEdgeIndexCache over the same array. */
	template <typename NodeType>
	TMap<const NodeType*, int32> MakeNodeIndex(const TArray<TSharedPtr<NodeType>>& Nodes)
	{
		TMap<const NodeType*, int32> IndexOf;
		IndexOf.Reserve(Nodes.Num());
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			if (Nodes[Index].IsValid())
			{
				IndexOf.Add(Nodes[Index].Get(), Index);
			}
		}
		return IndexOf;
	}

	/**
	 * Fill Out with the edges GetEdges returns for each node.
	 *
	 * Out's allocations are sized to this graph, so rebuilding for a smaller one releases the memory
	 * a larger one needed.
	 *
	 * @return the number of edges whose target is alive but missing from Nodes. Those are recorded
	 *         as INDEX_NONE, so a caller drawing from the cache will not draw them.
	 */
	template <typename NodeType, typename EdgesOfFn>
	int32 BuildEdgeIndexCache(const TArray<TSharedPtr<NodeType>>& Nodes, const TMap<const NodeType*, int32>& IndexOf,
		EdgesOfFn GetEdges, FEdgeIndexCache& Out)
	{
		int32 EdgeCount = 0;
		for (const TSharedPtr<NodeType>& Node : Nodes)
		{
			EdgeCount += Node.IsValid() ? GetEdges(*Node).Num() : 0;
		}

		Out.Targets.Empty(EdgeCount);
		Out.Offsets.Empty(Nodes.Num() + 1);
		int32 Unresolved = 0;
		for (const TSharedPtr<NodeType>& Node : Nodes)
		{
			Out.Offsets.Add(Out.Targets.Num());
			if (!Node.IsValid())
			{
				continue;
			}
			for (const TWeakPtr<NodeType>& Edge : GetEdges(*Node))
			{
				const TSharedPtr<NodeType> Target = Edge.Pin();
				const int32* Found = Target.IsValid() ? IndexOf.Find(Target.Get()) : nullptr;
				if (Target.IsValid() && !Found)
				{
					++Unresolved;
				}
				Out.Targets.Add(Found ? *Found : INDEX_NONE);
			}
		}
		Out.Offsets.Add(Out.Targets.Num());
		return Unresolved;
	}

	/**
	 * Every edge of the hard and soft caches reversed: Sources[Offsets[N]] up to Offsets[N + 1] are
	 * the nodes with an edge to N. Indexes the same node array as the caches it was built from.
	 */
	struct FReverseEdgeIndex
	{
		TArray<int32> Sources;
		/** NodeCount + 1 entries once built. */
		TArray<int32> Offsets;
	};

	/** Out's allocations are sized to this graph. Hard and Soft must be built for the same nodes. */
	void BuildReverseEdgeIndex(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft, FReverseEdgeIndex& Out);

	/**
	 * Which nodes the graph search's path highlighting marks, as flags indexed like the node array.
	 *
	 * The panel colours edge Node->Dep as on a path when, on the dependency side of the selection,
	 * Node is ReachableFromSelected and Dep CanReachMatched; on the referencer side, when both ends
	 * are ReachableFromMatched. Hard and soft edges count alike.
	 */
	struct FSearchPathSets
	{
		/** Matched nodes, and every node with a path to one. */
		TBitArray<> CanReachMatched;

		/** Matched nodes, and every node one has a path to. */
		TBitArray<> ReachableFromMatched;

		/**
		 * Every node with a path from the selection or from anything with a path to the selection.
		 * Wider than the selection's dependencies: it is what the per-node search it replaced
		 * marked, which puts a referencer's other dependencies on the selection's side too.
		 */
		TBitArray<> ReachableFromSelected;

		bool CanReachMatchedAt(int32 Index) const { return CanReachMatched.IsValidIndex(Index) && CanReachMatched[Index]; }
		bool ReachableFromMatchedAt(int32 Index) const { return ReachableFromMatched.IsValidIndex(Index) && ReachableFromMatched[Index]; }
		bool ReachableFromSelectedAt(int32 Index) const { return ReachableFromSelected.IsValidIndex(Index) && ReachableFromSelected[Index]; }

		void Reset()
		{
			CanReachMatched.Empty();
			ReachableFromMatched.Empty();
			ReachableFromSelected.Empty();
		}
	};

	/**
	 * Fill CanReachMatched and ReachableFromMatched, the two sets a selection change leaves alone.
	 * One pass over the graph each.
	 *
	 * @param Matched one flag per node; fewer flags than nodes counts the rest as unmatched.
	 */
	void ComputeMatchedPathSets(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft,
		const FReverseEdgeIndex& Reverse, const TBitArray<>& Matched, FSearchPathSets& Out);

	/**
	 * Fill ReachableFromSelected: one pass back over referencer edges from the selection, then one
	 * forward from everything that reached.
	 *
	 * @param SelectedIndex INDEX_NONE leaves the set empty.
	 */
	void ComputeSelectedPathSet(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft,
		const FReverseEdgeIndex& Reverse, int32 SelectedIndex, FSearchPathSets& Out);

	/**
	 * FSearchPathSets plus what they were computed for, so a caller can ask after every selection
	 * change and pay only for what changed: a click recomputes the selection's set alone, and a
	 * click that changes nothing recomputes nothing.
	 */
	class FSearchPathCache
	{
	public:
		/** Which sets an Update recomputed. */
		struct FUpdateResult
		{
			bool bMatchedSets = false;
			bool bSelectedSet = false;
		};

		/**
		 * @param GraphVersion must change whenever Hard or Soft is rebuilt.
		 * @param MatchesVersion must change whenever the matched nodes do.
		 * @param FillMatched sets the matched nodes' flags in an all-false array sized to the graph.
		 *        Called only when the matched sets are recomputed.
		 * @param SelectedIndex INDEX_NONE for no selection.
		 */
		FUpdateResult Update(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft, uint32 GraphVersion,
			uint32 MatchesVersion, TFunctionRef<void(TBitArray<>&)> FillMatched, int32 SelectedIndex);

		/** Drop the selection's set, as a deselect does, keeping the rest. */
		void ClearSelection();

		/** Forget everything, so the next Update recomputes all of it. */
		void Reset();

		const FSearchPathSets& GetSets() const { return Sets; }

		/**
		 * Whether the sets were computed for this selection with a match: anything else has no path
		 * to show, and sets kept from another selection would colour unrelated edges.
		 */
		bool IsComputedFor(int32 SelectedIndex) const
		{
			return bComputed && SelectedIndex != INDEX_NONE && ComputedSelectedIndex == SelectedIndex;
		}

		/** Built on the first update with a match and a selection, so a graph nobody searches never pays for it. */
		bool IsReverseIndexBuilt() const { return bReverseBuilt; }

	private:
		FSearchPathSets Sets;
		FReverseEdgeIndex Reverse;
		bool bReverseBuilt = false;
		bool bComputed = false;
		uint32 ComputedGraphVersion = 0;
		uint32 ComputedMatchesVersion = 0;
		bool bHasMatches = false;
		bool bMatchedSetsStale = false;
		TBitArray<> PendingMatched;
		int32 ComputedSelectedIndex = INDEX_NONE;
	};
}
