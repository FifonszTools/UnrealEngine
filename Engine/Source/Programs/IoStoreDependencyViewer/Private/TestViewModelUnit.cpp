// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IoStoreDependencyViewer.h"
#include "SDependencyGraphPanel.h"
#include "ViewerPresentation.h"

DEFINE_LOG_CATEGORY_STATIC(LogViewModelTest, Log, All);

/**
 * Unit tests for the viewer's presentation decisions, invoked via -TestViewModelUnit.
 *
 * These ran only inside Slate until ViewerPresentation was split out, so nothing exercised them.
 * Each case below states the behaviour the header's @return clauses promise, so a drift between
 * doc and code fails here rather than in review.
 */
namespace ViewModelTest
{
	using namespace IoStoreViewer;

	struct FTestResult
	{
		int32 NumPassed = 0;
		int32 NumFailed = 0;

		void Report(const FString& TestName, bool bPassed, const FString& Detail = FString())
		{
			if (bPassed)
			{
				UE_LOGF(LogViewModelTest, Display, "  [PASS] %ls", *TestName);
				++NumPassed;
			}
			else
			{
				UE_LOGF(LogViewModelTest, Error, "  [FAIL] %ls: %ls", *TestName, *Detail);
				++NumFailed;
			}
		}
	};

	TSharedPtr<FIoStoreAssetInfo> MakeAsset(const FString& FileName, uint64 PackageId, bool bOnDemand = false)
	{
		TSharedPtr<FIoStoreAssetInfo> Asset = MakeShared<FIoStoreAssetInfo>();
		Asset->FileName = FileName;
		Asset->PackageId = PackageId != 0 ? FPackageId::FromValue(PackageId) : FPackageId();
		Asset->ContainerName = bOnDemand ? TEXT("pakchunk0-WindowsClient.uondemandtoc") : TEXT("pakchunk0-WindowsClient.utoc");
		return Asset;
	}

	/**
	 * A graph with nothing behind it but a list of assets.
	 *
	 * Two jobs. The display-name cases below need an IAssetGraph where they used to pass a raw
	 * map. And because this is neither FAssetCollection nor FLoadedAssetView, the fact that it
	 * compiles and works is the evidence that the five accessors plus GetReadLock() really are
	 * the whole contract -- an interface only its own authors can implement is not one.
	 *
	 * It also counts lock requests, which is how RunAssetGraphTests checks that the base class
	 * asks the derived class for its lock on every public operation instead of reaching the
	 * containers some other way.
	 */
	class FFakeAssetGraph : public IAssetGraph
	{
	public:
		void Add(const TSharedPtr<FIoStoreAssetInfo>& Asset)
		{
			AllAssets.Add(Asset);
			PackageIdToAsset.Add(Asset->PackageId, Asset);
			ChunkIdToAsset.Add(Asset->ChunkId, Asset);
		}

		void AddReferencer(const FPackageId& Referenced, const FAssetDependency& Referencer)
		{
			PackageIdToReferencers.FindOrAdd(Referenced).Add(Referencer);
		}

		/** How many times the base class has asked this graph for its lock. */
		int32 GetLockRequestCount() const { return LockRequests; }

	protected:
		FCriticalSection* GetReadLock() const override
		{
			++LockRequests;
			return &Lock;
		}

		const TArray<TSharedPtr<FIoStoreAssetInfo>>& GetAllAssetsUnlocked() const override { return AllAssets; }
		const TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>& GetChunkIdToAssetUnlocked() const override { return ChunkIdToAsset; }
		const TMap<FPackageId, TSharedPtr<FIoStoreAssetInfo>>& GetPackageIdToAssetUnlocked() const override { return PackageIdToAsset; }
		const TMap<FPackageId, TArray<FAssetDependency>>& GetPackageIdToReferencersUnlocked() const override { return PackageIdToReferencers; }
		const TMap<FString, TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>>& GetContainerChunkMapsUnlocked() const override { return ContainerChunkMaps; }

	private:
		mutable FCriticalSection Lock;
		mutable int32 LockRequests = 0;

		TArray<TSharedPtr<FIoStoreAssetInfo>> AllAssets;
		TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> ChunkIdToAsset;
		TMap<FPackageId, TSharedPtr<FIoStoreAssetInfo>> PackageIdToAsset;
		TMap<FPackageId, TArray<FAssetDependency>> PackageIdToReferencers;
		TMap<FString, TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>>> ContainerChunkMaps;
	};

	void RunDisplayNameTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "GetDisplayFileName");

		Result.Report(TEXT("Invalid asset gives an empty name"),
			GetDisplayFileName(nullptr, nullptr).IsEmpty());

		// Resolve-able graph built first so the cases below can be made to fail if a guard is
		// removed, rather than passing because the lookup misses anyway.
		FFakeAssetGraph Graph;
		Graph.Add(MakeAsset(TEXT("/Game/Real/Name"), 1234));

		// Deliberately passed the populated graph: this asset shares id 1234, so if the
		// placeholder check stopped working the canonical name would be returned instead of its
		// own. Passing a null graph here would make the case pass either way.
		TSharedPtr<FIoStoreAssetInfo> Named = MakeAsset(TEXT("/Game/Foo/Bar"), 1234);
		Result.Report(TEXT("A real name wins over the canonical entry"),
			GetDisplayFileName(Named, &Graph) == TEXT("/Game/Foo/Bar"),
			GetDisplayFileName(Named, &Graph));

		// Placeholder with no graph to consult: returns its own placeholder rather than empty.
		TSharedPtr<FIoStoreAssetInfo> Placeholder = MakeAsset(TEXT("Chunk_1234"), 1234);
		Result.Report(TEXT("Placeholder with a null graph returns its own name"),
			GetDisplayFileName(Placeholder, nullptr) == TEXT("Chunk_1234"));

		// Placeholder resolved through the canonical variant -- the documented main case.
		Result.Report(TEXT("Placeholder resolves to the canonical variant's name"),
			GetDisplayFileName(Placeholder, &Graph) == TEXT("/Game/Real/Name"),
			GetDisplayFileName(Placeholder, &Graph));

		// Canonical is itself a placeholder: fall back, do not return an empty or a "Chunk_" from
		// the wrong entry.
		FFakeAssetGraph PlaceholderGraph;
		PlaceholderGraph.Add(MakeAsset(TEXT("Chunk_9999"), 1234));
		Result.Report(TEXT("Placeholder canonical falls back to the asset's own name"),
			GetDisplayFileName(Placeholder, &PlaceholderGraph) == TEXT("Chunk_1234"),
			GetDisplayFileName(Placeholder, &PlaceholderGraph));

		// An empty name is a placeholder too, per the load paths' fallback.
		TSharedPtr<FIoStoreAssetInfo> Empty = MakeAsset(FString(), 1234);
		Result.Report(TEXT("An empty name counts as a placeholder and resolves"),
			GetDisplayFileName(Empty, &Graph) == TEXT("/Game/Real/Name"));

		// No canonical entry for this package id at all.
		TSharedPtr<FIoStoreAssetInfo> Missing = MakeAsset(TEXT("Chunk_5555"), 5555);
		Result.Report(TEXT("Placeholder with no canonical entry keeps its own name"),
			GetDisplayFileName(Missing, &Graph) == TEXT("Chunk_5555"));

		// Invalid package id. The graph holds an entry under the INVALID id on purpose: with a
		// graph that only holds valid ids, the lookup misses regardless and the case would pass
		// whether or not the PackageId.IsValid() guard exists. Here, dropping that guard makes
		// the lookup succeed and return the wrong name, so this case actually covers the guard.
		FFakeAssetGraph InvalidIdGraph;
		InvalidIdGraph.Add(MakeAsset(TEXT("/Game/Must/NotBeUsed"), 0));
		TSharedPtr<FIoStoreAssetInfo> NoId = MakeAsset(TEXT("Chunk_0"), 0);
		Result.Report(TEXT("Placeholder with an invalid package id keeps its own name"),
			GetDisplayFileName(NoId, &InvalidIdGraph) == TEXT("Chunk_0"),
			GetDisplayFileName(NoId, &InvalidIdGraph));
	}

	void RunVariantColorTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "GetContainerVariantColor");

		const FLinearColor Neutral = GetContainerVariantColor(nullptr);
		Result.Report(TEXT("Invalid asset is neutral grey"),
			Neutral.R == Neutral.G && Neutral.G == Neutral.B);

		const FLinearColor OnDemand = GetContainerVariantColor(MakeAsset(TEXT("a"), 1, /*bOnDemand*/ true));
		const FLinearColor Resident = GetContainerVariantColor(MakeAsset(TEXT("a"), 1, /*bOnDemand*/ false));
		Result.Report(TEXT("On-demand and resident tints differ"), !OnDemand.Equals(Resident));
		Result.Report(TEXT("Neither variant tint is the neutral grey"),
			!OnDemand.Equals(Neutral) && !Resident.Equals(Neutral));
	}

	void RunContainerNodeColorTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "GetContainerNodeColor");

		const FLinearColor Matched = GetContainerNodeColor(/*bSearchMatch*/ true);
		const FLinearColor Unmatched = GetContainerNodeColor(/*bSearchMatch*/ false);

		Result.Report(TEXT("A container the search matched takes the search highlight"),
			Matched.Equals(SearchMatchNodeColor),
			FString::Printf(TEXT("got %s"), *Matched.ToString()));

		const float LuminanceGap = FMath::Abs(SearchMatchNodeColor.GetLuminance() - Unmatched.GetLuminance());
		Result.Report(TEXT("An unmatched container differs from the search highlight in brightness, so a match shows in greyscale"),
			LuminanceGap >= 0.15f,
			FString::Printf(TEXT("luminance gap %.3f"), LuminanceGap));
	}

	void RunVariantRefreshTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "DecideVariantRefresh");

		// With a selection, the mode does not matter: the lists resolve rows through the
		// preference and must be rebuilt.
		for (EGraphViewMode Mode : { EGraphViewMode::SelectedAssetDependencies,
									 EGraphViewMode::AllAssets,
									 EGraphViewMode::ContainerDependencies })
		{
			Result.Report(TEXT("A selection always rebuilds the selected asset"),
				DecideVariantRefresh(/*bHasSelection*/ true, Mode) == EVariantRefresh::SelectedAsset);
		}

		// This is the bug the old handler had: no selection in a selection-free mode did nothing.
		Result.Report(TEXT("No selection in AllAssets rebuilds the whole graph"),
			DecideVariantRefresh(false, EGraphViewMode::AllAssets) == EVariantRefresh::WholeGraph);
		// The no-ops: SelectedAssetDependencies draws nothing without a selection, and the
		// container graph collapses the variants and resolves without the preference, so a
		// rebuild there would reproduce the same graph.
		Result.Report(TEXT("No selection in SelectedAssetDependencies does nothing"),
			DecideVariantRefresh(false, EGraphViewMode::SelectedAssetDependencies) == EVariantRefresh::None);
		Result.Report(TEXT("No selection in ContainerDependencies does nothing"),
			DecideVariantRefresh(false, EGraphViewMode::ContainerDependencies) == EVariantRefresh::None);
	}
	/**
	 * The invariant the whole two-phase design rests on: every public operation goes through the
	 * derived class GetReadLock(), exactly once.
	 *
	 * Worth asserting by counting rather than by running threads, because both failure modes are
	 * silent. A missing lock breaks nothing observable -- it leaves a race that surfaces once in
	 * a thousand loads. A second lock is worse than it looks even though FCriticalSection is
	 * recursive: an operation that locks twice has a window between the two where the graph can
	 * change, and the two halves of its answer then describe different graphs.
	 */
	void RunEdgeThicknessTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "ContainerEdgeThickness");

		// The spread this has to cope with on a real build: a single reference at one end and
		// hundreds of thousands at the other. The property that matters is that both are legible.
		const float One = ContainerEdgeThickness(1);
		const float Heaviest = ContainerEdgeThickness(416271);

		Result.Report(TEXT("Zero and negative crossings give the minimum, not a zero-width line"),
			ContainerEdgeThickness(0) == MinContainerEdgeThickness
			&& ContainerEdgeThickness(-5) == MinContainerEdgeThickness);

		Result.Report(TEXT("A single reference is still visible"),
			One >= MinContainerEdgeThickness,
			FString::Printf(TEXT("%.2f"), One));

		Result.Report(TEXT("The heaviest real edge stays within the clamp"),
			Heaviest <= MaxContainerEdgeThickness,
			FString::Printf(TEXT("%.2f vs max %.2f"), Heaviest, MaxContainerEdgeThickness));

		// Monotonic, or a heavier dependency could draw thinner than a lighter one.
		Result.Report(TEXT("Thickness never decreases as crossings grow"),
			ContainerEdgeThickness(1) <= ContainerEdgeThickness(10)
			&& ContainerEdgeThickness(10) <= ContainerEdgeThickness(1000)
			&& ContainerEdgeThickness(1000) <= ContainerEdgeThickness(416271));

		// The point of log scaling: the gap between 1 and 1000 must be comparable to the gap
		// between 1000 and a million, which is what linear scaling destroys.
		const float LowDecades = ContainerEdgeThickness(1000) - One;
		const float HighDecades = ContainerEdgeThickness(1000000) - ContainerEdgeThickness(1000);
		Result.Report(TEXT("Equal decades get comparable thickness steps"),
			LowDecades > 0.0f && HighDecades > 0.0f && FMath::Abs(LowDecades - HighDecades) < LowDecades,
			FString::Printf(TEXT("1->1k gained %.2f, 1k->1M gained %.2f"), LowDecades, HighDecades));

		// A linear scale over this range would put a 1-reference edge at ~0.00002 of the max; this
		// is the assertion that we are not doing that.
		Result.Report(TEXT("A single reference is more than a tenth of the heaviest edge"),
			One > Heaviest * 0.1f,
			FString::Printf(TEXT("%.2f vs %.2f"), One, Heaviest));
	}

	void RunAssetGraphTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "IAssetGraph");

		const FPackageId Id = FPackageId::FromValue(1234);
		TSharedPtr<FIoStoreAssetInfo> Asset = MakeAsset(TEXT("/Game/Real/Name"), 1234);
		Asset->PackageName = TEXT("/Game/Real/Name");
		Asset->ChunkId = CreatePackageDataChunkId(Id);

		// A second asset, solely so the ForEachAsset case below can tell one lock for the whole
		// walk from one lock per asset. With a single asset both count 1 and the case is vacuous.
		TSharedPtr<FIoStoreAssetInfo> Second = MakeAsset(TEXT("/Game/Real/Other"), 5678);
		Second->ChunkId = CreatePackageDataChunkId(FPackageId::FromValue(5678));

		FFakeAssetGraph Graph;
		Graph.Add(Asset);
		Graph.Add(Second);
		Graph.AddReferencer(Id, FAssetDependency(FPackageId::FromValue(99), false));

		// Each case asserts the operation returns the right answer AND asked for the lock once.
		// Checking the answer too matters: an operation that returned a default without reading
		// anything would also take no lock, and would pass a lock-count-only check.
		auto CheckLocked = [&Graph, &Result](const TCHAR* Name, TFunctionRef<bool()> Op)
		{
			const int32 Before = Graph.GetLockRequestCount();
			const bool bCorrect = Op();
			const int32 LocksTaken = Graph.GetLockRequestCount() - Before;
			Result.Report(FString::Printf(TEXT("%s returns the right answer under exactly one lock"), Name),
				bCorrect && LocksTaken == 1,
				FString::Printf(TEXT("correct=%d locks=%d"), bCorrect ? 1 : 0, LocksTaken));
		};

		CheckLocked(TEXT("GetAssetCount"),
			[&Graph]() { return Graph.GetAssetCount() == 2; });

		CheckLocked(TEXT("FindAssetByPackageId"),
			[&Graph, &Asset, Id]() { return Graph.FindAssetByPackageId(Id) == Asset; });

		// The two-argument overload is the one with something to get wrong: it looks the asset up
		// and then resolves its variant, and those two steps have to happen under the same lock.
		CheckLocked(TEXT("FindAssetByPackageId with a variant preference"),
			[&Graph, &Asset, Id]() { return Graph.FindAssetByPackageId(Id, EContainerVariantPreference::Utoc) == Asset; });

		CheckLocked(TEXT("FindAssetByChunkId"),
			[&Graph, &Asset]() { return Graph.FindAssetByChunkId(Asset->ChunkId) == Asset; });

		CheckLocked(TEXT("FindAssetByPackageName"),
			[&Graph, &Asset]() { return Graph.FindAssetByPackageName(TEXT("/Game/Real/Name")) == Asset; });

		CheckLocked(TEXT("GetReferencersFor"),
			[&Graph, Id]() { return Graph.GetReferencersFor(Id).Num() == 1; });

		CheckLocked(TEXT("ResolvePreferredVariant"),
			[&Graph, &Asset]() { return Graph.ResolvePreferredVariant(Asset, EContainerVariantPreference::Utoc) == Asset; });

		// One lock for the whole walk, not one per asset: that is the reason bulk access is a
		// visitor instead of a getter.
		CheckLocked(TEXT("ForEachAsset"),
			[&Graph]()
			{
				int32 Visited = 0;
				Graph.ForEachAsset([&Visited](const TSharedPtr<FIoStoreAssetInfo>&) { ++Visited; });
				return Visited == 2;
			});

		// A miss still has to come back as a null rather than anything dereferenceable, and still
		// under the lock -- the lookup itself is what needs guarding, not the hit.
		CheckLocked(TEXT("A missing package id"),
			[&Graph]() { return !Graph.FindAssetByPackageId(FPackageId::FromValue(4321)).IsValid(); });

		CheckLocked(TEXT("A missing package name"),
			[&Graph]() { return !Graph.FindAssetByPackageName(TEXT("/Game/Not/Here")).IsValid(); });

		CheckLocked(TEXT("A package with no referencers"),
			[&Graph]() { return Graph.GetReferencersFor(FPackageId::FromValue(4321)).Num() == 0; });

		// An invalid input must not be treated as a key to look up.
		CheckLocked(TEXT("ResolvePreferredVariant on an invalid asset"),
			[&Graph]() { return !Graph.ResolvePreferredVariant(nullptr, EContainerVariantPreference::Utoc).IsValid(); });
	}
	/**
	 * IsBoxVisible decides what the graph panel draws, and the whole-build view depends on it
	 * excluding nearly everything: a node costs tens of KB of render data to draw, so a view that
	 * draws what it cannot show runs the process out of memory.
	 */
	void RunVisibilityTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "IsBoxVisible");

		// A 100x100 view, used by every case below.
		const float VL = 0.0f, VT = 0.0f, VR = 100.0f, VB = 100.0f;

		Result.Report(TEXT("A box inside the view is visible"),
			IsBoxVisible(10, 10, 50, 50, VL, VT, VR, VB));

		Result.Report(TEXT("A box past the right edge is not"),
			!IsBoxVisible(200, 10, 260, 50, VL, VT, VR, VB));

		Result.Report(TEXT("A box past the bottom edge is not"),
			!IsBoxVisible(10, 500, 50, 560, VL, VT, VR, VB));

		Result.Report(TEXT("A box above and left of the view is not"),
			!IsBoxVisible(-300, -300, -200, -200, VL, VT, VR, VB));

		Result.Report(TEXT("A box straddling an edge is visible"),
			IsBoxVisible(80, 80, 180, 180, VL, VT, VR, VB));

		Result.Report(TEXT("A box larger than the view, containing it, is visible"),
			IsBoxVisible(-500, -500, 500, 500, VL, VT, VR, VB));

		Result.Report(TEXT("Touching the edge counts as visible"),
			IsBoxVisible(100, 50, 150, 60, VL, VT, VR, VB));

		// The margin exists for labels and arrowheads drawn outside the node box. Documented as
		// growing the rect on all sides, so all four are checked -- the zoom-scaled margin for
		// curved edges rests on this.
		Result.Report(TEXT("Expand pulls in a box past the right edge"),
			!IsBoxVisible(150, 50, 160, 60, VL, VT, VR, VB)
			&& IsBoxVisible(150, 50, 160, 60, VL, VT, VR, VB, 64.0f));

		Result.Report(TEXT("Expand pulls in a box past the left edge"),
			!IsBoxVisible(-60, 50, -50, 60, VL, VT, VR, VB)
			&& IsBoxVisible(-60, 50, -50, 60, VL, VT, VR, VB, 64.0f));

		Result.Report(TEXT("Expand pulls in a box above the top edge"),
			!IsBoxVisible(50, -60, 60, -50, VL, VT, VR, VB)
			&& IsBoxVisible(50, -60, 60, -50, VL, VT, VR, VB, 64.0f));

		Result.Report(TEXT("Expand pulls in a box below the bottom edge"),
			!IsBoxVisible(50, 150, 60, 160, VL, VT, VR, VB)
			&& IsBoxVisible(50, 150, 60, 160, VL, VT, VR, VB, 64.0f));

		// The cull margin for curved edges has to cover how far a spline leaves its chord.
		Result.Report(TEXT("Cull margin never drops below the floor"),
			SplineCullMargin(0.0f) == MinCullMarginPixels
			&& SplineCullMargin(0.5f) == MinCullMarginPixels,
			FString::Printf(TEXT("%.1f at zoom 0.5"), SplineCullMargin(0.5f)));

		Result.Report(TEXT("Cull margin grows with zoom once past the floor"),
			SplineCullMargin(3.0f) > MinCullMarginPixels
			&& SplineCullMargin(3.0f) > SplineCullMargin(1.5f),
			FString::Printf(TEXT("%.1f at the 3.0 zoom cap"), SplineCullMargin(3.0f)));

		// SplineBowReach is what ties the margin to the curve, so it is checked against the cubic
		// DrawConnection actually builds rather than against its own definition. Evaluating the
		// Bezier at its midpoint fails if either the pull or the 3/4 derivation is wrong.
		{
			const FVector2D ChordStart(0.0, 0.0);
			const FVector2D ChordEnd(100.0, 0.0);
			constexpr double Bow = 40.0;
			const FVector2D Mid = (ChordStart + ChordEnd) * 0.5;
			const FVector2D Control = Mid + FVector2D(0.0, Bow);

			const FVector2D Handle0 = ChordStart + (Control - ChordStart) * SplineControlPull;
			const FVector2D Handle1 = ChordEnd + (Control - ChordEnd) * SplineControlPull;
			const FVector2D CurveMid = (ChordStart + 3.0 * Handle0 + 3.0 * Handle1 + ChordEnd) / 8.0;

			const double MeasuredReach = (CurveMid - Mid).Size() / Bow;
			Result.Report(TEXT("Bow reach matches the cubic DrawConnection draws"),
				FMath::IsNearlyEqual(MeasuredReach, static_cast<double>(SplineBowReach), 1e-6),
				FString::Printf(TEXT("cubic reaches %.6f of the bow, SplineBowReach is %.6f"),
					MeasuredReach, SplineBowReach));
		}

		// An edge drawn from a lower-right node to an upper-left one gives a reversed box;
		// culling that would drop real content.
		Result.Report(TEXT("A reversed box is normalised, not dropped"),
			IsBoxVisible(50, 50, 10, 10, VL, VT, VR, VB));

		// Edges are culled as segments: a long diagonal between two off-screen nodes has a box that
		// covers the view while the line misses it, and at build scale that was most of the edges.
		Result.Report(TEXT("A diagonal whose box covers the view but whose line misses it is culled"),
			IsBoxVisible(-50, 300, 300, -50, VL, VT, VR, VB)
			&& !IsSegmentVisible(-50, 300, 300, -50, VL, VT, VR, VB)
			&& !IsSegmentVisible(300, -50, -50, 300, VL, VT, VR, VB));

		Result.Report(TEXT("Expand pulls in a segment that only the grown view reaches"),
			IsSegmentVisible(-50, 300, 300, -50, VL, VT, VR, VB, 40.0f));

		Result.Report(TEXT("A segment crossing the view with both ends outside is visible"),
			IsSegmentVisible(-50, 50, 150, 50, VL, VT, VR, VB)
			&& IsSegmentVisible(150, 50, -50, 50, VL, VT, VR, VB));

		Result.Report(TEXT("A segment inside the view is visible"),
			IsSegmentVisible(10, 10, 20, 30, VL, VT, VR, VB));

		Result.Report(TEXT("A segment touching only a corner of the view counts as visible"),
			IsSegmentVisible(100, 100, 200, 0, VL, VT, VR, VB));

		Result.Report(TEXT("An axis-parallel segment is culled only when it runs outside the view"),
			!IsSegmentVisible(150, -50, 150, 150, VL, VT, VR, VB)
			&& IsSegmentVisible(50, -50, 50, 150, VL, VT, VR, VB)
			&& !IsSegmentVisible(-50, 150, 150, 150, VL, VT, VR, VB));

		Result.Report(TEXT("An empty view shows no segment"),
			!IsSegmentVisible(10, 10, 20, 20, 0, 0, 0, 0, 1000.0f));

		// At the zoom cap a long container edge bows the furthest and is drawn the widest. Its chord
		// is placed just far enough below the view that the stroke's inner edge still touches it.
		// Stroke reach follows Slate's spline batcher: (thickness / 2 + a 1 px filter) / layout scale.
		{
			constexpr float Zoom = 3.0f;
			const float Bow = SplineBowReach * SplineBowCapPixels * Zoom;
			for (const float LayoutScale : { 1.0f, 0.5f })
			{
				const float StrokeReach = (MaxContainerEdgeThickness * Zoom * 0.5f + 1.0f) / LayoutScale;
				const float ChordY = VB + Bow + StrokeReach - 0.5f;
				const float Margin = SplineCullMargin(Zoom, LayoutScale);
				Result.Report(FString::Printf(TEXT("A curved edge whose stroke reaches the view at the zoom cap is kept, layout scale %.1f"), LayoutScale),
					IsSegmentVisible(-5000, ChordY, 5000, ChordY, VL, VT, VR, VB, Margin),
					FString::Printf(TEXT("chord %.1f below the view, margin %.1f"), ChordY - VB, Margin));
			}
		}

		// An unmeasured or collapsed panel must not be treated as showing everything.
		Result.Report(TEXT("An empty view shows nothing"),
			!IsBoxVisible(10, 10, 50, 50, 0, 0, 0, 0));

		Result.Report(TEXT("An inverted view shows nothing"),
			!IsBoxVisible(10, 10, 50, 50, 100, 100, 0, 0));

		Result.Report(TEXT("Expand cannot inflate an empty view into a visible one"),
			!IsBoxVisible(10, 10, 50, 50, 0, 0, 0, 0, 1000.0f));
	}

	struct FTestEdgeNode
	{
		TArray<TWeakPtr<FTestEdgeNode>> Edges;
	};

	FEdgeIndexCache BuildTestCache(const TArray<TSharedPtr<FTestEdgeNode>>& Nodes, int32& OutUnresolved)
	{
		FEdgeIndexCache Cache;
		OutUnresolved = BuildEdgeIndexCache(Nodes, MakeNodeIndex(Nodes),
			[](const FTestEdgeNode& Node) -> const TArray<TWeakPtr<FTestEdgeNode>>& { return Node.Edges; }, Cache);
		return Cache;
	}

	FString DescribeCache(const FEdgeIndexCache& Cache)
	{
		auto Join = [](const TArray<int32>& Values)
		{
			return FString::JoinBy(Values, TEXT(","), [](int32 Value) { return FString::FromInt(Value); });
		};
		return FString::Printf(TEXT("offsets [%s] targets [%s]"), *Join(Cache.Offsets), *Join(Cache.Targets));
	}

	void RunEdgeIndexCacheTests(FTestResult& Result)
	{
		// The graph panel draws from this cache instead of pinning each edge, so a wrong index
		// draws a line to the wrong node, and a shifted slot misreads the per-edge count arrays.
		TSharedPtr<FTestEdgeNode> A = MakeShared<FTestEdgeNode>();
		TSharedPtr<FTestEdgeNode> B = MakeShared<FTestEdgeNode>();
		TSharedPtr<FTestEdgeNode> C = MakeShared<FTestEdgeNode>();
		A->Edges = { B, C };
		C->Edges = { A };

		int32 Unresolved = 0;
		{
			const FEdgeIndexCache Cache = BuildTestCache({ A, B, C }, Unresolved);
			Result.Report(TEXT("Edge cache targets follow each node's edges in order"),
				Cache.Offsets == TArray<int32>{ 0, 2, 2, 3 } && Cache.Targets == TArray<int32>{ 1, 2, 0 } && Unresolved == 0,
				DescribeCache(Cache));
			Result.Report(TEXT("Edge cache reports which node count it was built for"),
				Cache.IsBuiltFor(3) && !Cache.IsBuiltFor(2) && !Cache.IsBuiltFor(4));
		}

		{
			TSharedPtr<FTestEdgeNode> Gone = MakeShared<FTestEdgeNode>();
			A->Edges = { B, Gone, C };
			Gone.Reset();
			const FEdgeIndexCache Cache = BuildTestCache({ A, B, C }, Unresolved);
			Result.Report(TEXT("A dead edge keeps its slot as INDEX_NONE"),
				Cache.Targets == TArray<int32>{ 1, INDEX_NONE, 2, 0 } && Unresolved == 0,
				DescribeCache(Cache));
		}

		{
			TSharedPtr<FTestEdgeNode> Outsider = MakeShared<FTestEdgeNode>();
			A->Edges = { Outsider, B };
			const FEdgeIndexCache Cache = BuildTestCache({ A, B, C }, Unresolved);
			Result.Report(TEXT("An edge leaving the node array is INDEX_NONE and counted"),
				Cache.Targets == TArray<int32>{ INDEX_NONE, 1, 0 } && Unresolved == 1,
				FString::Printf(TEXT("%s, unresolved %d"), *DescribeCache(Cache), Unresolved));
		}

		{
			A->Edges = { B };
			const FEdgeIndexCache Cache = BuildTestCache({ A, nullptr, B }, Unresolved);
			Result.Report(TEXT("An empty node slot gets an empty range and shifts nothing"),
				Cache.Offsets == TArray<int32>{ 0, 1, 1, 1 } && Cache.Targets == TArray<int32>{ 2 },
				DescribeCache(Cache));
		}

		{
			const TArray<TSharedPtr<FTestEdgeNode>> Nodes = { A, B };
			const TMap<const FTestEdgeNode*, int32> IndexOf = MakeNodeIndex(Nodes);
			auto EdgesOf = [](const FTestEdgeNode& Node) -> const TArray<TWeakPtr<FTestEdgeNode>>& { return Node.Edges; };

			FEdgeIndexCache Cache;
			A->Edges.Init(B, 1000);
			BuildEdgeIndexCache(Nodes, IndexOf, EdgesOf, Cache);
			const int32 LargeCapacity = Cache.Targets.Max();

			A->Edges = { B };
			BuildEdgeIndexCache(Nodes, IndexOf, EdgesOf, Cache);
			Result.Report(TEXT("Rebuilding for a smaller graph releases the larger one's memory"),
				LargeCapacity >= 1000 && Cache.Targets.Max() < 100,
				FString::Printf(TEXT("capacity %d after 1000 edges, %d after 1"), LargeCapacity, Cache.Targets.Max()));
		}
	}

	/** Named nodes with edges between them, for the search path cases. */
	struct FPathTestGraph
	{
		TArray<TSharedPtr<FGraphNode>> Nodes;

		void Add(std::initializer_list<const TCHAR*> Names)
		{
			for (const TCHAR* Name : Names)
			{
				if (Name == nullptr)
				{
					Nodes.Add(nullptr);
					continue;
				}
				TSharedPtr<FGraphNode> Node = MakeShared<FGraphNode>();
				Node->DisplayName = Name;
				Nodes.Add(Node);
			}
		}

		TSharedPtr<FGraphNode> operator[](const TCHAR* Name) const
		{
			const TSharedPtr<FGraphNode>* Found = Nodes.FindByPredicate(
				[Name](const TSharedPtr<FGraphNode>& Node) { return Node.IsValid() && Node->DisplayName == Name; });
			check(Found);
			return *Found;
		}

		void Hard(const TCHAR* From, const TCHAR* To) { (*this)[From]->HardDependencies.Add((*this)[To]); }
		void Soft(const TCHAR* From, const TCHAR* To) { (*this)[From]->SoftDependencies.Add((*this)[To]); }

		/** Names of the flagged nodes in node order, so a mismatch reads as the sets themselves. */
		FString Describe(const TBitArray<>& Flags) const
		{
			TArray<FString> Names;
			for (int32 Index = 0; Index < Nodes.Num(); ++Index)
			{
				if (Flags.IsValidIndex(Index) && Flags[Index] && Nodes[Index].IsValid())
				{
					Names.Add(Nodes[Index]->DisplayName);
				}
			}
			return FString::Join(Names, TEXT(","));
		}

		FSearchPathSets Compute(std::initializer_list<const TCHAR*> Matched, const TCHAR* Selected) const
		{
			TSet<TSharedPtr<FGraphNode>> MatchedNodes;
			for (const TCHAR* Name : Matched)
			{
				MatchedNodes.Add((*this)[Name]);
			}
			return ComputeSearchPathSets(Nodes, MatchedNodes, Selected ? (*this)[Selected] : nullptr);
		}
	};

	void ReportPathSets(FTestResult& Result, const FString& GraphName, const FPathTestGraph& Graph, const FSearchPathSets& Sets,
		const TCHAR* ExpectedCanReachMatched, const TCHAR* ExpectedReachableFromMatched, const TCHAR* ExpectedReachableFromSelected)
	{
		auto ReportSet = [&](const TCHAR* SetName, const TBitArray<>& Flags, const TCHAR* Expected)
		{
			const FString Actual = Graph.Describe(Flags);
			Result.Report(FString::Printf(TEXT("%s: %s is {%s}"), *GraphName, SetName, Expected),
				Actual == Expected, FString::Printf(TEXT("got {%s}"), *Actual));
		};
		ReportSet(TEXT("can reach a match"), Sets.CanReachMatched, ExpectedCanReachMatched);
		ReportSet(TEXT("reachable from a match"), Sets.ReachableFromMatched, ExpectedReachableFromMatched);
		ReportSet(TEXT("reachable from the selection's side"), Sets.ReachableFromSelected, ExpectedReachableFromSelected);
	}

	void RunSearchPathTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "Search path sets");

		// These pin what the per-node recursion the panel used to run marked. The sets drive which
		// edges draw blue, so a different set is a different picture.
		{
			// R2 -> R1 -> S, with S's referencer R1 also depending on C. An empty slot checks the sets
			// stay indexed like the node array.
			FPathTestGraph Graph;
			Graph.Add({ TEXT("R2"), TEXT("R1"), TEXT("S"), nullptr, TEXT("A"), TEXT("B"), TEXT("C"), TEXT("M"), TEXT("D"), TEXT("Y"), TEXT("X") });
			Graph.Hard(TEXT("R2"), TEXT("R1"));
			Graph.Hard(TEXT("R1"), TEXT("S"));
			Graph.Soft(TEXT("R1"), TEXT("C"));
			Graph.Hard(TEXT("S"), TEXT("A"));
			Graph.Soft(TEXT("S"), TEXT("B"));
			Graph.Hard(TEXT("A"), TEXT("M"));
			Graph.Soft(TEXT("Y"), TEXT("M"));
			Graph.Hard(TEXT("M"), TEXT("D"));
			Graph.Hard(TEXT("C"), TEXT("D"));
			ReportPathSets(Result, TEXT("Acyclic graph"), Graph, Graph.Compute({ TEXT("M") }, TEXT("S")),
				TEXT("R2,R1,S,A,M,Y"), TEXT("M,D"), TEXT("R2,R1,S,A,B,C,M,D"));
		}

		{
			// P is both a referencer and a dependency of S; A-B and M-N are cycles; Z reaches the
			// match but is unconnected to S.
			FPathTestGraph Graph;
			Graph.Add({ TEXT("S"), TEXT("P"), TEXT("A"), TEXT("B"), TEXT("M"), TEXT("N"), TEXT("Z") });
			Graph.Hard(TEXT("S"), TEXT("A"));
			Graph.Hard(TEXT("S"), TEXT("P"));
			Graph.Soft(TEXT("P"), TEXT("S"));
			Graph.Hard(TEXT("A"), TEXT("B"));
			Graph.Hard(TEXT("B"), TEXT("M"));
			Graph.Soft(TEXT("B"), TEXT("A"));
			Graph.Hard(TEXT("M"), TEXT("N"));
			Graph.Hard(TEXT("N"), TEXT("M"));
			Graph.Soft(TEXT("Z"), TEXT("M"));
			ReportPathSets(Result, TEXT("Cycles"), Graph, Graph.Compute({ TEXT("M") }, TEXT("S")),
				TEXT("S,P,A,B,M,N,Z"), TEXT("M,N"), TEXT("S,P,A,B,M,N"));
		}

		{
			// One match is a referencer of the selection, the other one of its dependencies.
			FPathTestGraph Graph;
			Graph.Add({ TEXT("S"), TEXT("A"), TEXT("M1"), TEXT("B"), TEXT("M2"), TEXT("Q") });
			Graph.Hard(TEXT("S"), TEXT("A"));
			Graph.Hard(TEXT("A"), TEXT("M1"));
			Graph.Soft(TEXT("S"), TEXT("B"));
			Graph.Hard(TEXT("M2"), TEXT("S"));
			Graph.Hard(TEXT("Q"), TEXT("B"));
			ReportPathSets(Result, TEXT("Matches on both sides"), Graph, Graph.Compute({ TEXT("M1"), TEXT("M2") }, TEXT("S")),
				TEXT("S,A,M1,M2"), TEXT("S,A,M1,B,M2"), TEXT("S,A,M1,B,M2"));
		}

		{
			FPathTestGraph Graph;
			Graph.Add({ TEXT("R"), TEXT("S"), TEXT("A") });
			Graph.Hard(TEXT("R"), TEXT("S"));
			Graph.Soft(TEXT("S"), TEXT("A"));
			ReportPathSets(Result, TEXT("Selection is the match"), Graph, Graph.Compute({ TEXT("S") }, TEXT("S")),
				TEXT("R,S"), TEXT("S,A"), TEXT("R,S,A"));
			ReportPathSets(Result, TEXT("No match"), Graph, Graph.Compute({}, TEXT("S")),
				TEXT(""), TEXT(""), TEXT(""));
			ReportPathSets(Result, TEXT("No selection"), Graph, Graph.Compute({ TEXT("A") }, nullptr),
				TEXT(""), TEXT(""), TEXT(""));
		}

		{
			// Changed on purpose. The recursion cached a node as unable to reach a match when the only
			// way on was back into a node still being visited, so with S's edge to P first it left P
			// out. Every pass is a whole-graph flood now, which has no visiting order to depend on.
			FPathTestGraph Graph;
			Graph.Add({ TEXT("S"), TEXT("P"), TEXT("A"), TEXT("M") });
			Graph.Hard(TEXT("S"), TEXT("P"));
			Graph.Hard(TEXT("S"), TEXT("A"));
			Graph.Soft(TEXT("P"), TEXT("S"));
			Graph.Hard(TEXT("A"), TEXT("M"));
			ReportPathSets(Result, TEXT("Cycle through the selection, visited first"), Graph, Graph.Compute({ TEXT("M") }, TEXT("S")),
				TEXT("S,P,A,M"), TEXT("M"), TEXT("S,P,A,M"));
		}
	}

	/** Hard edges only, given as target lists per node. */
	void BuildTestEdgeCaches(const TArray<TArray<int32>>& Targets, FEdgeIndexCache& OutHard, FEdgeIndexCache& OutSoft)
	{
		OutHard = FEdgeIndexCache();
		OutSoft = FEdgeIndexCache();
		for (const TArray<int32>& NodeTargets : Targets)
		{
			OutHard.Offsets.Add(OutHard.Targets.Num());
			OutHard.Targets.Append(NodeTargets);
			OutSoft.Offsets.Add(0);
		}
		OutHard.Offsets.Add(OutHard.Targets.Num());
		OutSoft.Offsets.Add(0);
	}

	void RunSearchPathCacheTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "Search path cache");

		// 0 -> 1 -> 3 <- 2, match on 3.
		FEdgeIndexCache Hard;
		FEdgeIndexCache Soft;
		BuildTestEdgeCaches({ { 1 }, { 3 }, { 3 }, {} }, Hard, Soft);

		TArray<int32> MatchedIndices = { 3 };
		auto FillMatched = [&MatchedIndices](TBitArray<>& Matched)
		{
			for (int32 Index : MatchedIndices)
			{
				Matched[Index] = true;
			}
		};
		auto Describe = [](const FSearchPathCache::FUpdateResult& Update)
		{
			return FString::Printf(TEXT("matched %d, selected %d"), Update.bMatchedSets, Update.bSelectedSet);
		};

		{
			FSearchPathCache Unsearched;
			Unsearched.Update(Hard, Soft, 1, 1, [](TBitArray<>&) {}, 1);
			Result.Report(TEXT("With no match the reverse index is not built and no set is filled"),
				!Unsearched.IsReverseIndexBuilt() && !Unsearched.IsComputedFor(1)
					&& Unsearched.GetSets().CanReachMatched.Num() == 0
					&& Unsearched.GetSets().ReachableFromMatched.Num() == 0,
				FString::Printf(TEXT("reverse built %d"), Unsearched.IsReverseIndexBuilt()));
		}

		FSearchPathCache Cache;
		FSearchPathCache::FUpdateResult Update = Cache.Update(Hard, Soft, 1, 1, FillMatched, 1);
		Result.Report(TEXT("The first update computes every set"),
			Update.bMatchedSets && Update.bSelectedSet && Cache.GetSets().ReachableFromSelectedAt(3), Describe(Update));
		Result.Report(TEXT("The sets belong only to the selection they were computed for"),
			Cache.IsComputedFor(1) && !Cache.IsComputedFor(2) && !Cache.IsComputedFor(INDEX_NONE));

		Update = Cache.Update(Hard, Soft, 1, 1, FillMatched, 1);
		Result.Report(TEXT("Selecting the same node again recomputes nothing"),
			!Update.bMatchedSets && !Update.bSelectedSet, Describe(Update));

		Update = Cache.Update(Hard, Soft, 1, 1, FillMatched, 2);
		Result.Report(TEXT("A new selection recomputes only the selection's set"),
			!Update.bMatchedSets && Update.bSelectedSet
				&& !Cache.GetSets().ReachableFromSelectedAt(0) && Cache.GetSets().ReachableFromSelectedAt(2),
			Describe(Update));

		MatchedIndices = { 1 };
		Update = Cache.Update(Hard, Soft, 1, 2, FillMatched, 2);
		Result.Report(TEXT("A new search recomputes the match sets and keeps the selection's"),
			Update.bMatchedSets && !Update.bSelectedSet
				&& Cache.GetSets().CanReachMatchedAt(0) && !Cache.GetSets().CanReachMatchedAt(2),
			Describe(Update));

		BuildTestEdgeCaches({ { 1 }, {}, { 1 }, {} }, Hard, Soft);
		Update = Cache.Update(Hard, Soft, 2, 2, FillMatched, 2);
		Result.Report(TEXT("A rebuilt graph recomputes every set"),
			Update.bMatchedSets && Update.bSelectedSet && Cache.GetSets().CanReachMatchedAt(2)
				&& !Cache.GetSets().ReachableFromSelectedAt(3),
			Describe(Update));

		MatchedIndices.Empty();
		Cache.Update(Hard, Soft, 2, 3, FillMatched, 2);
		Update = Cache.Update(Hard, Soft, 2, 3, FillMatched, 0);
		Result.Report(TEXT("With no match a new selection recomputes nothing"),
			!Update.bMatchedSets && !Update.bSelectedSet && Cache.GetSets().ReachableFromSelected.Num() == 0,
			Describe(Update));

		MatchedIndices = { 1 };
		Cache.Update(Hard, Soft, 2, 4, FillMatched, 0);
		Cache.ClearSelection();
		const bool bCurrentAfterDeselect = Cache.IsComputedFor(0);
		Update = Cache.Update(Hard, Soft, 2, 4, FillMatched, 0);
		Result.Report(TEXT("After a deselect the sets belong to no selection"), !bCurrentAfterDeselect);
		Result.Report(TEXT("Reselecting after a deselect recomputes the selection's set"),
			!Update.bMatchedSets && Update.bSelectedSet && Cache.GetSets().ReachableFromSelectedAt(1),
			Describe(Update));

		MatchedIndices = { 3 };
		Cache.Update(Hard, Soft, 2, 5, FillMatched, 2);
		MatchedIndices.Empty();
		Cache.Update(Hard, Soft, 2, 6, FillMatched, 2);
		{
			// Nothing is drawn from the matched sets without a selection, so they wait for one.
			MatchedIndices = { 3 };
			FSearchPathCache NoSelection;
			FSearchPathCache::FUpdateResult Waiting = NoSelection.Update(Hard, Soft, 1, 1, FillMatched, INDEX_NONE);
			Result.Report(TEXT("A search with no selection computes no path sets and builds no reverse index"),
				!Waiting.bMatchedSets && !NoSelection.IsReverseIndexBuilt() && NoSelection.GetSets().CanReachMatched.Num() == 0,
				Describe(Waiting));
			FSearchPathCache::FUpdateResult Selected = NoSelection.Update(Hard, Soft, 1, 1, FillMatched, 0);
			Result.Report(TEXT("The first selection after a search computes the matched sets"),
				Selected.bMatchedSets && Selected.bSelectedSet && NoSelection.IsComputedFor(0)
					&& NoSelection.GetSets().CanReachMatchedAt(3) && NoSelection.GetSets().ReachableFromMatchedAt(3),
				Describe(Selected));
		}

		Result.Report(TEXT("Clearing the search leaves the selected node with no path sets"),
			!Cache.IsComputedFor(2) && Cache.GetSets().CanReachMatched.Num() == 0 && Cache.GetSets().ReachableFromMatched.Num() == 0
				&& Cache.GetSets().ReachableFromSelected.Num() == 0);
	}

	/** A cycle through a referencer chain ends the chain there instead of dropping it. */
	void RunReferencerPathTests(FTestResult& Result)
	{
		UE_LOGF(LogViewModelTest, Display, "Referencer paths");

		// A and B reference each other, and A references Selected: B's only referencer is already on the chain.
		FPathTestGraph Graph;
		Graph.Add({ TEXT("Selected"), TEXT("A"), TEXT("B") });
		Graph.Hard(TEXT("A"), TEXT("Selected"));
		Graph.Hard(TEXT("B"), TEXT("A"));
		Graph.Hard(TEXT("A"), TEXT("B"));

		TMap<TSharedPtr<FGraphNode>, TArray<TSharedPtr<FGraphNode>>> ReverseEdges;
		for (const TSharedPtr<FGraphNode>& Node : Graph.Nodes)
		{
			for (const TWeakPtr<FGraphNode>& Dependency : Node->HardDependencies)
			{
				ReverseEdges.FindOrAdd(Dependency.Pin()).Add(Node);
			}
		}

		auto Names = [](const TArray<TArray<TSharedPtr<FGraphNode>>>& Paths)
		{
			TArray<FString> Lines;
			for (const TArray<TSharedPtr<FGraphNode>>& Path : Paths)
			{
				TArray<FString> Parts;
				for (const TSharedPtr<FGraphNode>& Node : Path)
				{
					Parts.Add(Node->DisplayName);
				}
				Lines.Add(FString::Join(Parts, TEXT(">")));
			}
			Lines.Sort();
			return FString::Join(Lines, TEXT(" "));
		};

		TArray<TArray<TSharedPtr<FGraphNode>>> Paths;
		CollectReferencerPaths(ReverseEdges, Graph[TEXT("Selected")],
			[](const TSharedPtr<FGraphNode>&, const TSharedPtr<FGraphNode>&) { return true; }, 10, Paths);
		Result.Report(TEXT("A cycle through the chain ends it instead of dropping it"),
			Names(Paths) == TEXT("Selected>A>B"), Names(Paths));

		Paths.Reset();
		CollectReferencerPaths(ReverseEdges, Graph[TEXT("Selected")],
			[](const TSharedPtr<FGraphNode>& Referencer, const TSharedPtr<FGraphNode>&) { return Referencer->DisplayName != TEXT("B"); }, 10, Paths);
		Result.Report(TEXT("An edge Include rejects ends the chain at the node before it"),
			Names(Paths) == TEXT("Selected>A"), Names(Paths));
	}

	void RunLargeGraphSearchPathTest(FTestResult& Result)
	{
		// A binary tree of 2^20 nodes, every 1024th also pointing back at its parent with a soft edge
		// so the floods have cycles to cross. Click cost on this graph was the
		// measurement for replacing the per-node recursion, which is quadratic and cannot finish.
		const int32 NodeCount = 1 << 20;
		FEdgeIndexCache Hard;
		FEdgeIndexCache Soft;
		Hard.Offsets.Reserve(NodeCount + 1);
		Soft.Offsets.Reserve(NodeCount + 1);
		for (int32 Node = 0; Node < NodeCount; ++Node)
		{
			Hard.Offsets.Add(Hard.Targets.Num());
			for (int32 Child = 2 * Node + 1; Child <= 2 * Node + 2 && Child < NodeCount; ++Child)
			{
				Hard.Targets.Add(Child);
			}
			Soft.Offsets.Add(Soft.Targets.Num());
			if (Node > 0 && Node % 1024 == 0)
			{
				Soft.Targets.Add((Node - 1) / 2);
			}
		}
		Hard.Offsets.Add(Hard.Targets.Num());
		Soft.Offsets.Add(Soft.Targets.Num());

		// Match a deep leaf; select a node on another branch. Every node is a descendant of the
		// root, which reaches the selection, so the selection's side is the whole graph.
		const int32 MatchedIndex = NodeCount - 1;
		const int32 FirstSelection = 5;
		const int32 SecondSelection = 6;
		auto FillMatched = [MatchedIndex](TBitArray<>& Matched) { Matched[MatchedIndex] = true; };

		FSearchPathCache Cache;
		const double SearchStart = FPlatformTime::Seconds();
		Cache.Update(Hard, Soft, 1, 1, FillMatched, FirstSelection);
		const double SearchSeconds = FPlatformTime::Seconds() - SearchStart;

		const double ClickStart = FPlatformTime::Seconds();
		const FSearchPathCache::FUpdateResult Click = Cache.Update(Hard, Soft, 1, 1, FillMatched, SecondSelection);
		const double ClickSeconds = FPlatformTime::Seconds() - ClickStart;

		const double RepeatStart = FPlatformTime::Seconds();
		const FSearchPathCache::FUpdateResult Repeat = Cache.Update(Hard, Soft, 1, 1, FillMatched, SecondSelection);
		const double RepeatSeconds = FPlatformTime::Seconds() - RepeatStart;

		UE_LOGF(LogViewModelTest, Display, "  %d nodes, %d edges: search %.1f ms, click %.1f ms, repeated click %.3f ms",
			NodeCount, Hard.Targets.Num() + Soft.Targets.Num(), SearchSeconds * 1000.0, ClickSeconds * 1000.0, RepeatSeconds * 1000.0);

		const FSearchPathSets& Sets = Cache.GetSets();
		Result.Report(TEXT("On a 1M-node graph the selection's side is the whole graph"),
			Sets.ReachableFromSelected.CountSetBits() == NodeCount,
			FString::Printf(TEXT("%d of %d"), Sets.ReachableFromSelected.CountSetBits(), NodeCount));
		Result.Report(TEXT("On a 1M-node graph the root and the match's parent can reach the match"),
			Sets.CanReachMatchedAt(0) && Sets.CanReachMatchedAt((MatchedIndex - 1) / 2) && !Sets.CanReachMatchedAt(MatchedIndex - 1));
		Result.Report(TEXT("On a 1M-node graph a click recomputes only the selection's set, and a repeat nothing"),
			!Click.bMatchedSets && Click.bSelectedSet && !Repeat.bMatchedSets && !Repeat.bSelectedSet);
	}

	FContainerLoadStats MakeLoadStats(int32 Attempted, TArray<TPair<FString, int32>> Reasons, bool bFinished = true)
	{
		FContainerLoadStats Stats;
		Stats.Attempted = Attempted;
		for (const TPair<FString, int32>& Reason : Reasons)
		{
			Stats.FailureReasons.Add(Reason.Key, Reason.Value);
			Stats.Failed += Reason.Value;
		}
		Stats.Loaded = Attempted - Stats.Failed;
		Stats.bFinished = bFinished;
		return Stats;
	}

	/**
	 * DescribePartialLoad decides whether the GUI shows its partial-load banner. The case that
	 * matters is the one from the field: every .utoc rejected for its TOC version while the
	 * .uondemandtoc files still fill the view.
	 */
	void RunPartialLoadBannerTests(FTestResult& Result)
	{
		const FString VersionReason = TEXT("Container was built by a newer engine than this tool: TOC version 12, highest supported 11.");

		Result.Report(TEXT("A complete load shows no banner"),
			DescribePartialLoad(MakeLoadStats(174, {})).IsEmpty());

		const FString Field = DescribePartialLoad(MakeLoadStats(174, { { VersionReason, 105 } }));
		Result.Report(TEXT("105 of 174 containers rejected shows a banner with both counts and the reason"),
			Field.Contains(TEXT("105 of 174 containers failed")) && Field.Contains(TEXT("105 container(s): ") + VersionReason),
			Field);

		Result.Report(TEXT("A load that never finished shows a banner even with nothing failed yet"),
			!DescribePartialLoad(MakeLoadStats(0, {}, /*bFinished*/ false)).IsEmpty());

		TArray<TPair<FString, int32>> Many = { { TEXT("r1"), 1 }, { TEXT("r5"), 5 }, { TEXT("r2"), 2 }, { TEXT("r4"), 4 }, { TEXT("r3"), 3 } };
		const FString Capped = DescribePartialLoad(MakeLoadStats(20, Many));
		const int32 R5 = Capped.Find(TEXT("5 container(s): r5"));
		const int32 R4 = Capped.Find(TEXT("4 container(s): r4"));
		const int32 R3 = Capped.Find(TEXT("3 container(s): r3"));
		Result.Report(TEXT("Banner lists the reasons covering the most containers first, capped, and counts the rest"),
			R5 != INDEX_NONE && R5 < R4 && R4 < R3 && !Capped.Contains(TEXT(": r2")) && !Capped.Contains(TEXT(": r1"))
				&& Capped.Contains(TEXT("and 2 more reason(s)")),
			Capped);

		const FString LongReason = FString::ChrN(5000, TEXT('x'));
		const FString Long = DescribePartialLoad(MakeLoadStats(10, { { LongReason, 1 } }));
		Result.Report(TEXT("A very long reason is cut so the banner keeps a bounded height"),
			Long.Contains(FString::ChrN(MaxPartialLoadBannerReasonLength - 3, TEXT('x')) + TEXT("..."))
				&& !Long.Contains(FString::ChrN(MaxPartialLoadBannerReasonLength - 2, TEXT('x'))),
			Long.Left(300));
	}
}

bool RunTestViewModelUnit()
{
	UE_LOGF(LogViewModelTest, Display, "========================================");
	UE_LOGF(LogViewModelTest, Display, "Viewer presentation unit tests");
	UE_LOGF(LogViewModelTest, Display, "========================================");

	ViewModelTest::FTestResult Result;
	ViewModelTest::RunDisplayNameTests(Result);
	ViewModelTest::RunVariantColorTests(Result);
	ViewModelTest::RunContainerNodeColorTests(Result);
	ViewModelTest::RunVariantRefreshTests(Result);
	ViewModelTest::RunAssetGraphTests(Result);
	ViewModelTest::RunEdgeThicknessTests(Result);
	ViewModelTest::RunVisibilityTests(Result);
	ViewModelTest::RunEdgeIndexCacheTests(Result);
	ViewModelTest::RunSearchPathTests(Result);
	ViewModelTest::RunSearchPathCacheTests(Result);
	ViewModelTest::RunLargeGraphSearchPathTest(Result);
	ViewModelTest::RunReferencerPathTests(Result);
	ViewModelTest::RunPartialLoadBannerTests(Result);

	UE_LOGF(LogViewModelTest, Display, "========================================");
	UE_LOGF(LogViewModelTest, Display, "Summary: %d passed, %d failed", Result.NumPassed, Result.NumFailed);
	UE_LOGF(LogViewModelTest, Display, "========================================");
	return Result.NumFailed == 0;
}
