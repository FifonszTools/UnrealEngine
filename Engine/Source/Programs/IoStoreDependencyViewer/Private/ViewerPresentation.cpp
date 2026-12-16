// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ViewerPresentation.h"

namespace IoStoreViewer
{
	namespace
	{
		// Both load paths fall back to this exact form when a container cannot name a chunk
		// (ContainerLoadTask.cpp and OnDemandContainerLoadTask.h).
		bool IsPlaceholderName(const FString& Name)
		{
			return Name.IsEmpty() || Name.StartsWith(TEXT("Chunk_"));
		}
	}

	FString GetDisplayFileName(
		const TSharedPtr<FIoStoreAssetInfo>& AssetInfo,
		const IAssetGraph* Graph)
	{
		if (!AssetInfo.IsValid())
		{
			return FString();
		}

		if (!IsPlaceholderName(AssetInfo->FileName) || !Graph || !AssetInfo->PackageId.IsValid())
		{
			return AssetInfo->FileName;
		}

		// Canonicalize maps the package id to the .utoc entry, and that is the variant carrying
		// the directory-index name -- see FAssetCollection::Canonicalize.
		const TSharedPtr<FIoStoreAssetInfo> Canonical = Graph->FindAssetByPackageId(AssetInfo->PackageId);
		if (Canonical.IsValid() && !IsPlaceholderName(Canonical->FileName))
		{
			return Canonical->FileName;
		}

		return AssetInfo->FileName;
	}

	float ContainerEdgeThickness(int32 Crossings)
	{
		if (Crossings <= 0)
		{
			return MinContainerEdgeThickness;
		}
		// log10 scaled so a decade of weight is a fixed step of thickness, then clamped: the
		// top of the range is reached around a million references, past the heaviest edge seen.
		const float Steps = FMath::LogX(10.0f, static_cast<float>(Crossings));
		return FMath::Clamp(
			MinContainerEdgeThickness + Steps * 1.35f,
			MinContainerEdgeThickness,
			MaxContainerEdgeThickness);
	}

	float SplineCullMargin(float ZoomLevel, float LayoutScale)
	{
		const float StrokeReach = (MaxContainerEdgeThickness * ZoomLevel * 0.5f + StrokeFilterPixels)
			/ FMath::Max(LayoutScale, KINDA_SMALL_NUMBER);
		return FMath::Max(MinCullMarginPixels, SplineBowReach * SplineBowCapPixels * ZoomLevel + StrokeReach);
	}

	bool IsBoxVisible(
		float BoxLeft, float BoxTop, float BoxRight, float BoxBottom,
		float ViewLeft, float ViewTop, float ViewRight, float ViewBottom,
		float Expand)
	{
		// An inverted or empty visible rect means there is nothing to draw into. Checked before
		// expanding, so a zero-area rect cannot be inflated into a visible one.
		if (ViewRight <= ViewLeft || ViewBottom <= ViewTop)
		{
			return false;
		}

		// Normalised so a box given as (right, left) or with a negative size still tests correctly.
		const float Left = FMath::Min(BoxLeft, BoxRight);
		const float Right = FMath::Max(BoxLeft, BoxRight);
		const float Top = FMath::Min(BoxTop, BoxBottom);
		const float Bottom = FMath::Max(BoxTop, BoxBottom);

		return Right >= ViewLeft - Expand
			&& Left <= ViewRight + Expand
			&& Bottom >= ViewTop - Expand
			&& Top <= ViewBottom + Expand;
	}

	bool IsSegmentVisible(
		float StartX, float StartY, float EndX, float EndY,
		float ViewLeft, float ViewTop, float ViewRight, float ViewBottom,
		float Expand)
	{
		if (!IsBoxVisible(StartX, StartY, EndX, EndY, ViewLeft, ViewTop, ViewRight, ViewBottom, Expand))
		{
			return false;
		}

		// Liang-Barsky: clip the segment's parameter range against each side of the grown rect.
		const float DeltaX = EndX - StartX;
		const float DeltaY = EndY - StartY;
		const float Direction[4] = { -DeltaX, DeltaX, -DeltaY, DeltaY };
		const float Distance[4] = {
			StartX - (ViewLeft - Expand), (ViewRight + Expand) - StartX,
			StartY - (ViewTop - Expand), (ViewBottom + Expand) - StartY };

		float Enter = 0.0f;
		float Exit = 1.0f;
		for (int32 Side = 0; Side < 4; ++Side)
		{
			if (Direction[Side] == 0.0f)
			{
				if (Distance[Side] < 0.0f)
				{
					return false;
				}
				continue;
			}
			const float Crossing = Distance[Side] / Direction[Side];
			if (Direction[Side] < 0.0f)
			{
				Enter = FMath::Max(Enter, Crossing);
			}
			else
			{
				Exit = FMath::Min(Exit, Crossing);
			}
			if (Enter > Exit)
			{
				return false;
			}
		}
		return true;
	}

	FLinearColor GetContainerVariantColor(const TSharedPtr<FIoStoreAssetInfo>& AssetInfo)
	{
		if (!AssetInfo.IsValid())
		{
			return FLinearColor(0.7f, 0.7f, 0.7f);
		}
		return AssetInfo->IsOnDemandContainer()
			? FLinearColor(0.78f, 0.55f, 1.0f)   // Purple-ish for .uondemandtoc
			: FLinearColor(1.0f, 0.62f, 0.55f);  // Salmon for .utoc / resident
	}

	FLinearColor GetContainerNodeColor(bool bSearchMatch)
	{
		return bSearchMatch ? SearchMatchNodeColor : FLinearColor(0.13f, 0.14f, 0.16f);
	}

	EVariantRefresh DecideVariantRefresh(bool bHasSelection, EGraphViewMode ViewMode)
	{
		if (bHasSelection)
		{
			return EVariantRefresh::SelectedAsset;
		}
		const bool bNothingToRebuild =
			ViewMode == EGraphViewMode::SelectedAssetDependencies ||
			ViewMode == EGraphViewMode::ContainerDependencies;
		return bNothingToRebuild ? EVariantRefresh::None : EVariantRefresh::WholeGraph;
	}

	FString DescribePartialLoad(const FContainerLoadStats& Stats)
	{
		if (Stats.IsComplete())
		{
			return FString();
		}

		// Failed of Attempted, as the CLI reports it: Loaded understates what is on screen,
		// because a .uondemandtoc counts as one failure when any container inside it fails.
		FString Text = Stats.bFinished
			? FString::Printf(TEXT("PARTIAL LOAD: %d of %d containers failed to load. This view shows only part of the build."),
				Stats.Failed, Stats.Attempted)
			: FString(TEXT("PARTIAL LOAD: the container load did not finish. This view may show only part of the build."));

		TArray<TPair<FString, int32>> Reasons = Stats.FailureReasons.Array();
		Reasons.StableSort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });

		const int32 Shown = FMath::Min(Reasons.Num(), MaxPartialLoadBannerReasons);
		for (int32 Index = 0; Index < Shown; ++Index)
		{
			const FString& Reason = Reasons[Index].Key;
			const FString ShownReason = Reason.Len() > MaxPartialLoadBannerReasonLength
				? Reason.Left(MaxPartialLoadBannerReasonLength - 3) + TEXT("...")
				: Reason;
			Text += FString::Printf(TEXT("\n%d container(s): %s"), Reasons[Index].Value, *ShownReason);
		}
		if (Reasons.Num() > Shown)
		{
			Text += FString::Printf(TEXT("\n...and %d more reason(s); see the log."), Reasons.Num() - Shown);
		}
		return Text;
	}
}

namespace IoStoreViewer
{
	namespace
	{
		int32 NodeCountOf(const FEdgeIndexCache& Cache)
		{
			return FMath::Max(Cache.Offsets.Num() - 1, 0);
		}

		template <typename FnType>
		void ForEachTarget(const FEdgeIndexCache& Cache, int32 Node, FnType&& Fn)
		{
			for (int32 Edge = Cache.Offsets[Node]; Edge < Cache.Offsets[Node + 1]; ++Edge)
			{
				Fn(Cache.Targets[Edge]);
			}
		}

		/**
		 * Set every node reachable from the set flags, following the edges ForEachNeighbour gives.
		 * Each node is pushed once, so a pass is linear in the nodes and edges it reaches.
		 */
		template <typename ForEachNeighbourFn>
		void Flood(TBitArray<>& InOutReached, ForEachNeighbourFn&& ForEachNeighbour)
		{
			TArray<int32> Pending;
			for (TConstSetBitIterator<> It(InOutReached); It; ++It)
			{
				Pending.Add(It.GetIndex());
			}

			while (Pending.Num() > 0)
			{
				const int32 Node = Pending.Pop(EAllowShrinking::No);
				ForEachNeighbour(Node, [&InOutReached, &Pending](int32 Next)
				{
					if (Next != INDEX_NONE && !InOutReached[Next])
					{
						InOutReached[Next] = true;
						Pending.Add(Next);
					}
				});
			}
		}

		void FloodDependencies(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft, TBitArray<>& InOutReached)
		{
			Flood(InOutReached, [&Hard, &Soft](int32 Node, auto&& Visit)
			{
				ForEachTarget(Hard, Node, Visit);
				ForEachTarget(Soft, Node, Visit);
			});
		}

		void FloodReferencers(const FReverseEdgeIndex& Reverse, TBitArray<>& InOutReached)
		{
			Flood(InOutReached, [&Reverse](int32 Node, auto&& Visit)
			{
				for (int32 Edge = Reverse.Offsets[Node]; Edge < Reverse.Offsets[Node + 1]; ++Edge)
				{
					Visit(Reverse.Sources[Edge]);
				}
			});
		}
	}

	void BuildReverseEdgeIndex(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft, FReverseEdgeIndex& Out)
	{
		const int32 NodeCount = NodeCountOf(Hard);
		check(NodeCountOf(Soft) == NodeCount);

		// Counting sort by target: count into Offsets, prefix-sum, then place each source.
		Out.Offsets.Empty(NodeCount + 1);
		Out.Offsets.AddZeroed(NodeCount + 1);
		auto CountEdges = [&Out](int32 Target)
		{
			if (Target != INDEX_NONE)
			{
				++Out.Offsets[Target + 1];
			}
		};
		for (int32 Node = 0; Node < NodeCount; ++Node)
		{
			ForEachTarget(Hard, Node, CountEdges);
			ForEachTarget(Soft, Node, CountEdges);
		}
		for (int32 Node = 0; Node < NodeCount; ++Node)
		{
			Out.Offsets[Node + 1] += Out.Offsets[Node];
		}

		Out.Sources.Empty(Out.Offsets[NodeCount]);
		Out.Sources.AddUninitialized(Out.Offsets[NodeCount]);
		TArray<int32> Next(Out.Offsets.GetData(), NodeCount);
		for (int32 Node = 0; Node < NodeCount; ++Node)
		{
			auto PlaceEdge = [&Out, &Next, Node](int32 Target)
			{
				if (Target != INDEX_NONE)
				{
					Out.Sources[Next[Target]++] = Node;
				}
			};
			ForEachTarget(Hard, Node, PlaceEdge);
			ForEachTarget(Soft, Node, PlaceEdge);
		}
	}

	void ComputeMatchedPathSets(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft,
		const FReverseEdgeIndex& Reverse, const TBitArray<>& Matched, FSearchPathSets& Out)
	{
		const int32 NodeCount = NodeCountOf(Hard);
		Out.CanReachMatched.Init(false, NodeCount);
		for (TConstSetBitIterator<> It(Matched); It && It.GetIndex() < NodeCount; ++It)
		{
			Out.CanReachMatched[It.GetIndex()] = true;
		}
		Out.ReachableFromMatched = Out.CanReachMatched;

		FloodReferencers(Reverse, Out.CanReachMatched);
		FloodDependencies(Hard, Soft, Out.ReachableFromMatched);
	}

	void ComputeSelectedPathSet(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft,
		const FReverseEdgeIndex& Reverse, int32 SelectedIndex, FSearchPathSets& Out)
	{
		const int32 NodeCount = NodeCountOf(Hard);
		if (SelectedIndex < 0 || SelectedIndex >= NodeCount)
		{
			Out.ReachableFromSelected.Empty();
			return;
		}

		Out.ReachableFromSelected.Init(false, NodeCount);
		Out.ReachableFromSelected[SelectedIndex] = true;
		FloodReferencers(Reverse, Out.ReachableFromSelected);
		FloodDependencies(Hard, Soft, Out.ReachableFromSelected);
	}

	FSearchPathCache::FUpdateResult FSearchPathCache::Update(const FEdgeIndexCache& Hard, const FEdgeIndexCache& Soft,
		uint32 GraphVersion, uint32 MatchesVersion, TFunctionRef<void(TBitArray<>&)> FillMatched, int32 SelectedIndex)
	{
		FUpdateResult Result;
		const bool bGraphChanged = !bComputed || GraphVersion != ComputedGraphVersion;
		if (bGraphChanged)
		{
			Reverse = FReverseEdgeIndex();
			bReverseBuilt = false;
		}

		if (bGraphChanged || MatchesVersion != ComputedMatchesVersion)
		{
			PendingMatched = TBitArray<>(false, NodeCountOf(Hard));
			FillMatched(PendingMatched);
			bHasMatches = PendingMatched.Contains(true);
			bMatchedSetsStale = bHasMatches;
			Sets.CanReachMatched.Empty();
			Sets.ReachableFromMatched.Empty();
		}

		// With no selection nothing is drawn from the matched sets, so they wait for one.
		if (bMatchedSetsStale && SelectedIndex != INDEX_NONE)
		{
			if (!bReverseBuilt)
			{
				BuildReverseEdgeIndex(Hard, Soft, Reverse);
				bReverseBuilt = true;
			}
			ComputeMatchedPathSets(Hard, Soft, Reverse, PendingMatched, Sets);
			bMatchedSetsStale = false;
			Result.bMatchedSets = true;
		}

		// Nothing is on a path without a match, so the selection's set waits until there is one.
		const int32 EffectiveSelectedIndex = bHasMatches ? SelectedIndex : INDEX_NONE;
		if (bGraphChanged || EffectiveSelectedIndex != ComputedSelectedIndex)
		{
			ComputeSelectedPathSet(Hard, Soft, Reverse, EffectiveSelectedIndex, Sets);
			Result.bSelectedSet = true;
		}

		bComputed = true;
		ComputedGraphVersion = GraphVersion;
		ComputedMatchesVersion = MatchesVersion;
		ComputedSelectedIndex = EffectiveSelectedIndex;
		return Result;
	}

	void FSearchPathCache::ClearSelection()
	{
		Sets.ReachableFromSelected.Empty();
		ComputedSelectedIndex = INDEX_NONE;
	}

	void FSearchPathCache::Reset()
	{
		Sets.Reset();
		Reverse = FReverseEdgeIndex();
		bReverseBuilt = false;
		bComputed = false;
		bHasMatches = false;
		bMatchedSetsStale = false;
		PendingMatched.Empty();
		ComputedSelectedIndex = INDEX_NONE;
	}
}
