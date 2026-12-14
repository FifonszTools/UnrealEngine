// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetCollection.h"
#include "IoStoreDependencyViewer.h"
#include "IoStoreLoader.h"

#include "Containers/StringConv.h"
#include "IO/IoChunkId.h"
#include "IO/IoDispatcher.h"

/**
 * Unit tests for FAssetCollection covering the two invariants from CL 55220889:
 *
 *   1. Canonicalize: when two containers list the same packageId (e.g. .o.utoc
 *      and .utoc both list a package's ExportBundleData chunk), the
 *      lexicographically-last container's asset becomes the canonical entry
 *      in PackageIdToAsset. For "pakchunk0-WindowsClient.o.utoc" vs
 *      "pakchunk0-WindowsClient.utoc" the first differing character (after the
 *      shared "pakchunk0-WindowsClient." prefix) is 'o' vs 'u', and 'o' < 'u'
 *      — so ".o.utoc" sorts first. Canonicalize uses ascending sort with
 *      last-wins, which makes the .utoc variant canonical.
 *
 *   2. ComputeInclusiveSizes: when a root asset's HardDependencies target a
 *      package that exists in two containers with different Sizes, the
 *      inclusive walk resolves the dep via Root's own container first (via
 *      ContainerChunkMaps) and falls back to the canonical PackageIdToAsset
 *      only when the dep doesn't live in Root's container.
 *
 * Invoked via -TestAssetCollectionUnit on the CLI. RunTestAssetCollectionUnit
 * returns bool (true on PASS, false on FAIL); the caller maps that to the
 * process exit code. Diagnostics go to LogAssetCollectionTest.
 */

DEFINE_LOG_CATEGORY_STATIC(LogAssetCollectionTest, Log, All);

namespace AssetCollectionTest
{
	// Synth a packageId from a small integer for deterministic test inputs.
	static FPackageId MakePackageId(uint64 Value)
	{
		// FPackageId is a uint64 wrapper. Production code derives the id by
		// hashing a package path; for tests we use FromValue to inject the raw
		// uint64 directly, which keeps the ids stable across runs/platforms.
		return FPackageId::FromValue(Value);
	}

	// Build a chunkId for the package's ExportBundleData chunk — same recipe
	// the loader uses (CreatePackageDataChunkId).
	static FIoChunkId MakeChunkId(uint64 PackageIdValue)
	{
		return CreatePackageDataChunkId(MakePackageId(PackageIdValue));
	}

	// Build a single asset with a known packageId / container / size.
	static TSharedPtr<FIoStoreAssetInfo> MakeAsset(
		uint64 PackageIdValue,
		const FString& ContainerName,
		uint64 Size,
		uint64 CompressedSize)
	{
		TSharedPtr<FIoStoreAssetInfo> Asset = MakeShared<FIoStoreAssetInfo>();
		Asset->ChunkId = MakeChunkId(PackageIdValue);
		Asset->PackageId = MakePackageId(PackageIdValue);
		Asset->ContainerName = ContainerName;
		Asset->Size = Size;
		Asset->CompressedSize = CompressedSize;
		Asset->FileName = FString::Printf(TEXT("synthetic_pkg_%llu"), PackageIdValue);
		Asset->PackageName = Asset->FileName;
		return Asset;
	}

	// Register an array of assets with the collection under the given
	// DisplayContainerName, mirroring what FContainerLoadTask::Run does.
	static void RegisterContainer(
		FAssetCollection& Collection,
		const FString& DisplayContainerName,
		TArray<TSharedPtr<FIoStoreAssetInfo>> Assets)
	{
		TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> ChunkMap;
		ChunkMap.Reserve(Assets.Num());
		for (const TSharedPtr<FIoStoreAssetInfo>& Asset : Assets)
		{
			ChunkMap.Add(Asset->ChunkId, Asset);
		}
		Collection.RegisterContainerAssets(DisplayContainerName, MoveTemp(Assets), ChunkMap);
	}

	// Find the asset for a packageId via the collection's canonical map.
	static TSharedPtr<FIoStoreAssetInfo> FindCanonicalAsset(
		const FAssetCollection& Collection,
		uint64 PackageIdValue)
	{
		return Collection.FindAssetByPackageId(MakePackageId(PackageIdValue));
	}

	struct FTestResult
	{
		int32 NumPassed = 0;
		int32 NumFailed = 0;

		void Report(const FString& TestName, bool bPassed, const FString& Detail = FString())
		{
			if (bPassed)
			{
				UE_LOGF(LogAssetCollectionTest, Display, "  [PASS] %ls", *TestName);
				++NumPassed;
			}
			else
			{
				UE_LOGF(LogAssetCollectionTest, Error, "  [FAIL] %ls: %ls", *TestName, *Detail);
				++NumFailed;
			}
		}
	};

	// --------------------------------------------------------------------
	// Test 1: Canonicalize picks lexicographically-last container's asset
	//
	// "pakchunk0-WindowsClient.o.utoc" sorts before "pakchunk0-WindowsClient.utoc"
	// because at the first differing character ('o' vs 'u' after the shared
	// "pakchunk0-WindowsClient." prefix) 'o' < 'u'. Ascending sort + last-wins
	// therefore makes the .utoc variant the canonical one — matching the design
	// intent of "primary container beats optional".
	// --------------------------------------------------------------------
	static void RunCanonicalizeTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "Test 1: Canonicalize lex-last container wins for shared packageId");

		FAssetCollection Collection;

		constexpr uint64 SharedPackageIdValue = 0xCAFEF00D'BAADBEEFULL;

		// Optional variant — sorts first alphabetically.
		TArray<TSharedPtr<FIoStoreAssetInfo>> OAssets;
		OAssets.Add(MakeAsset(SharedPackageIdValue, TEXT("pakchunk0-WindowsClient.o.utoc"), /*Size=*/100, /*CompressedSize=*/50));
		RegisterContainer(Collection, TEXT("pakchunk0-WindowsClient.o.utoc"), MoveTemp(OAssets));

		// Primary variant — sorts after .o.utoc.
		TArray<TSharedPtr<FIoStoreAssetInfo>> Assets;
		Assets.Add(MakeAsset(SharedPackageIdValue, TEXT("pakchunk0-WindowsClient.utoc"), /*Size=*/200, /*CompressedSize=*/120));
		RegisterContainer(Collection, TEXT("pakchunk0-WindowsClient.utoc"), MoveTemp(Assets));

		Collection.Canonicalize();

		TSharedPtr<FIoStoreAssetInfo> Canonical = FindCanonicalAsset(Collection, SharedPackageIdValue);
		const bool bFound = Canonical.IsValid();
		Result.Report(TEXT("Canonical entry exists"), bFound, TEXT("PackageIdToAsset.Find returned null"));
		if (!bFound) return;

		const bool bRightContainer = Canonical->ContainerName == TEXT("pakchunk0-WindowsClient.utoc");
		Result.Report(TEXT("Canonical container is the primary .utoc, not .o.utoc"),
			bRightContainer,
			FString::Printf(TEXT("got ContainerName='%s'"), *Canonical->ContainerName));

		const bool bRightSize = Canonical->Size == 200;
		Result.Report(TEXT("Canonical asset's Size matches the primary variant (200)"),
			bRightSize,
			FString::Printf(TEXT("got Size=%llu, expected 200"), Canonical->Size));
	}

	// --------------------------------------------------------------------
	// Test 2: ComputeInclusiveSizes prefers same-container variant for deps
	//
	// Root asset in container A has a HardDependency on package D. D has two
	// variants: one in A (Size 100) and one in B (Size 200). Inclusive walk
	// should pick A's variant (same container as Root) and yield
	// RootSize + 100, not RootSize + 200.
	// --------------------------------------------------------------------
	static void RunSameContainerInclusiveSizeTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "Test 2: ComputeInclusiveSizes prefers same-container variant of a dep");

		FAssetCollection Collection;

		constexpr uint64 RootPkg = 0x1111ULL;
		constexpr uint64 DepPkg  = 0x2222ULL;
		constexpr uint64 ASize = 1000;
		constexpr uint64 DepSizeInA = 100;
		constexpr uint64 DepSizeInB = 200;

		// Container A: holds Root (with a hard dep on DepPkg) AND a variant of DepPkg.
		TArray<TSharedPtr<FIoStoreAssetInfo>> AAssets;
		{
			TSharedPtr<FIoStoreAssetInfo> Root = MakeAsset(RootPkg, TEXT("ContainerA.utoc"), ASize, ASize);
			Root->HardDependencies.Add(FAssetDependency(MakePackageId(DepPkg), false));
			AAssets.Add(MoveTemp(Root));
			AAssets.Add(MakeAsset(DepPkg, TEXT("ContainerA.utoc"), DepSizeInA, DepSizeInA));
		}
		RegisterContainer(Collection, TEXT("ContainerA.utoc"), MoveTemp(AAssets));

		// Container B: holds another variant of DepPkg with a different Size.
		TArray<TSharedPtr<FIoStoreAssetInfo>> BAssets;
		BAssets.Add(MakeAsset(DepPkg, TEXT("ContainerB.utoc"), DepSizeInB, DepSizeInB));
		RegisterContainer(Collection, TEXT("ContainerB.utoc"), MoveTemp(BAssets));

		// Canonicalize picks B's variant for the global PackageIdToAsset (B > A
		// lexicographically). Without the same-container preference,
		// ComputeInclusiveSizes would resolve Root's dep on DepPkg via the
		// canonical entry (B's Size=200) and produce ASize + 200. With the
		// same-container preference, it picks A's Size=100 first.
		Collection.Canonicalize();
		Collection.ComputeInclusiveSizes();

		// Find Root by chunkId.
		const FIoChunkId RootChunkId = MakeChunkId(RootPkg);
		const TSharedPtr<FIoStoreAssetInfo> Root = Collection.FindAssetByChunkId(RootChunkId);
		const bool bFoundRoot = Root.IsValid();
		Result.Report(TEXT("Root asset registered"), bFoundRoot, TEXT("ChunkIdToAsset.Find returned null"));
		if (!bFoundRoot) return;

		const uint64 Expected = ASize + DepSizeInA;
		const bool bRightInclusive = Root->InclusiveSize == Expected;
		Result.Report(
			FString::Printf(TEXT("Root->InclusiveSize == %llu (same-container variant chosen)"), Expected),
			bRightInclusive,
			FString::Printf(TEXT("got InclusiveSize=%llu, expected %llu"), Root->InclusiveSize, Expected));
	}

	// --------------------------------------------------------------------
	// Test 3: ComputeInclusiveSizes falls back to canonical when the dep's
	// not in Root's container.
	// --------------------------------------------------------------------
	static void RunCrossContainerFallbackTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "Test 3: ComputeInclusiveSizes falls back to canonical map for cross-container deps");

		FAssetCollection Collection;

		constexpr uint64 RootPkg = 0x3333ULL;
		constexpr uint64 DepPkg  = 0x4444ULL;
		constexpr uint64 RootSize = 500;
		constexpr uint64 DepSizeInB = 80;

		// Container A: holds Root only, with a hard dep on DepPkg (which is NOT in A).
		TArray<TSharedPtr<FIoStoreAssetInfo>> AAssets;
		{
			TSharedPtr<FIoStoreAssetInfo> Root = MakeAsset(RootPkg, TEXT("ContainerA.utoc"), RootSize, RootSize);
			Root->HardDependencies.Add(FAssetDependency(MakePackageId(DepPkg), false));
			AAssets.Add(MoveTemp(Root));
		}
		RegisterContainer(Collection, TEXT("ContainerA.utoc"), MoveTemp(AAssets));

		// Container B: holds DepPkg.
		TArray<TSharedPtr<FIoStoreAssetInfo>> BAssets;
		BAssets.Add(MakeAsset(DepPkg, TEXT("ContainerB.utoc"), DepSizeInB, DepSizeInB));
		RegisterContainer(Collection, TEXT("ContainerB.utoc"), MoveTemp(BAssets));

		Collection.Canonicalize();
		Collection.ComputeInclusiveSizes();

		const FIoChunkId RootChunkId = MakeChunkId(RootPkg);
		const TSharedPtr<FIoStoreAssetInfo> Root = Collection.FindAssetByChunkId(RootChunkId);
		Result.Report(TEXT("Root asset registered"), Root.IsValid(), TEXT("ChunkIdToAsset.Find returned null"));
		if (!Root.IsValid()) return;

		const uint64 Expected = RootSize + DepSizeInB;
		const bool bRightInclusive = Root->InclusiveSize == Expected;
		Result.Report(
			FString::Printf(TEXT("Root->InclusiveSize == %llu (fell back to canonical for cross-container dep)"), Expected),
			bRightInclusive,
			FString::Printf(TEXT("got InclusiveSize=%llu, expected %llu"), Root->InclusiveSize, Expected));
	}
	// Twin resolution the Container Dependencies graph relies on: from either side of a
	// .utoc/.uondemandtoc pair, a package in the pair resolves back into the same pair, and
	// a package with no twin resolves to the container that has it.
	static void RunVariantResolveTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "--- Test: ResolvePreferredVariant twin resolution ---");

		FAssetCollection Collection;
		const uint64 PairedPkg = 0x3000;
		const uint64 UtocOnlyPkg = 0x3001;

		TArray<TSharedPtr<FIoStoreAssetInfo>> UtocAssets;
		UtocAssets.Add(MakeAsset(PairedPkg, TEXT("pakchunk1-WindowsClient.utoc"), 10, 10));
		RegisterContainer(Collection, TEXT("pakchunk1-WindowsClient.utoc"), MoveTemp(UtocAssets));

		TArray<TSharedPtr<FIoStoreAssetInfo>> OnDemandAssets;
		OnDemandAssets.Add(MakeAsset(PairedPkg, TEXT("pakchunk1-WindowsClient.uondemandtoc"), 10, 10));
		RegisterContainer(Collection, TEXT("pakchunk1-WindowsClient.uondemandtoc"), MoveTemp(OnDemandAssets));

		TArray<TSharedPtr<FIoStoreAssetInfo>> OtherAssets;
		OtherAssets.Add(MakeAsset(UtocOnlyPkg, TEXT("pakchunk2-WindowsClient.utoc"), 10, 10));
		RegisterContainer(Collection, TEXT("pakchunk2-WindowsClient.utoc"), MoveTemp(OtherAssets));

		Collection.Canonicalize();

		const TSharedPtr<FIoStoreAssetInfo> Paired = FindCanonicalAsset(Collection, PairedPkg);
		const TSharedPtr<FIoStoreAssetInfo> UtocOnly = FindCanonicalAsset(Collection, UtocOnlyPkg);
		Result.Report(TEXT("Canonical assets exist"), Paired.IsValid() && UtocOnly.IsValid(), TEXT("PackageIdToAsset.Find returned null"));
		if (!Paired.IsValid() || !UtocOnly.IsValid()) return;

		// Pins the Canonicalize ordering that the whole twin-loading feature rests on. The
		// .utoc entry must win the collapse because its directory index is the only source of
		// file names for a twinned container -- the .uondemandtoc has none. The resolve
		// assertions below pass either way (resolving to the variant you are already on is a
		// no-op), so without this the ordering is untested and a sort change would silently
		// send ~26% of a real build back to exporting as Chunk_<hex>.
		Result.Report(TEXT("Canonical variant of a twinned pair is the .utoc one"),
			Paired->ContainerName == TEXT("pakchunk1-WindowsClient.utoc"),
			Paired->ContainerName);

		const TSharedPtr<FIoStoreAssetInfo> AsOnDemand = Collection.ResolvePreferredVariant(Paired, EContainerVariantPreference::OnDemandToc);
		Result.Report(TEXT("Paired package resolves to the .uondemandtoc twin"),
			AsOnDemand.IsValid() && AsOnDemand->ContainerName == TEXT("pakchunk1-WindowsClient.uondemandtoc"),
			AsOnDemand.IsValid() ? AsOnDemand->ContainerName : TEXT("null"));

		const TSharedPtr<FIoStoreAssetInfo> AsUtoc = Collection.ResolvePreferredVariant(AsOnDemand, EContainerVariantPreference::Utoc);
		Result.Report(TEXT("Paired package resolves back to the .utoc twin"),
			AsUtoc.IsValid() && AsUtoc->ContainerName == TEXT("pakchunk1-WindowsClient.utoc"),
			AsUtoc.IsValid() ? AsUtoc->ContainerName : TEXT("null"));

		const TSharedPtr<FIoStoreAssetInfo> NoTwin = Collection.ResolvePreferredVariant(UtocOnly, EContainerVariantPreference::OnDemandToc);
		Result.Report(TEXT("Package without a twin keeps its own container"), NoTwin == UtocOnly,
			NoTwin.IsValid() ? NoTwin->ContainerName : TEXT("null"));

		// The .uondemandtoc twin registered last; the chunk map must still agree with PackageIdToAsset.
		const TSharedPtr<FIoStoreAssetInfo> ByChunk = Collection.FindAssetByChunkId(MakeChunkId(PairedPkg));
		Result.Report(TEXT("ChunkIdToAsset picks the same variant as PackageIdToAsset, independent of load order"),
			ByChunk == Paired,
			ByChunk.IsValid() ? ByChunk->ContainerName : TEXT("null"));
	}

	// Each container listing a package adds the same referencer edges; Canonicalize keeps
	// the first of each (PackageId, hard/soft) pair in order.
	static void RunReferencerDedupeTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "--- Test: Canonicalize drops duplicate referencers ---");

		FAssetCollection Collection;
		const FPackageId Target = MakePackageId(0x4000);
		const FPackageId RefA = MakePackageId(0x4001);
		const FPackageId RefB = MakePackageId(0x4002);

		Collection.AddReferencer(Target, FAssetDependency(RefA, false));
		Collection.AddReferencer(Target, FAssetDependency(RefA, false));
		Collection.AddReferencer(Target, FAssetDependency(RefA, true));
		Collection.AddReferencer(Target, FAssetDependency(RefB, false));
		Collection.AddReferencer(Target, FAssetDependency(RefA, false));

		Collection.Canonicalize();

		const TArray<FAssetDependency> After = Collection.GetReferencersFor(Target);
		const bool bDeduped = After.Num() == 3
			&& After[0].PackageId == RefA && !After[0].bIsSoftReference
			&& After[1].PackageId == RefA && After[1].bIsSoftReference
			&& After[2].PackageId == RefB && !After[2].bIsSoftReference;
		Result.Report(TEXT("Referencers deduplicated by (PackageId, hard/soft), order kept"), bDeduped,
			FString::Printf(TEXT("got %d entries"), After.Num()));
	}
	// The hand-off from the loading phase to the loaded one. A view is built by moving a
	// finished collection in, so the two things worth pinning are that nothing is lost in the
	// move, and that a view, once published, is not affected by what happens to the collection
	// afterwards -- that second property is the entire reason the split exists.
	static void RunLoadedViewTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "--- Test: FLoadedAssetView publish ---");

		const uint64 PairedPkg = 0x4000;
		const uint64 PlainPkg = 0x4001;
		const FPackageId PairedId = MakePackageId(PairedPkg);

		FAssetCollection Collection;

		TArray<TSharedPtr<FIoStoreAssetInfo>> UtocAssets;
		UtocAssets.Add(MakeAsset(PairedPkg, TEXT("pakchunk1-WindowsClient.utoc"), 10, 10));
		UtocAssets.Add(MakeAsset(PlainPkg, TEXT("pakchunk1-WindowsClient.utoc"), 20, 20));
		RegisterContainer(Collection, TEXT("pakchunk1-WindowsClient.utoc"), MoveTemp(UtocAssets));

		TArray<TSharedPtr<FIoStoreAssetInfo>> OnDemandAssets;
		OnDemandAssets.Add(MakeAsset(PairedPkg, TEXT("pakchunk1-WindowsClient.uondemandtoc"), 10, 10));
		RegisterContainer(Collection, TEXT("pakchunk1-WindowsClient.uondemandtoc"), MoveTemp(OnDemandAssets));

		Collection.AddReferencer(PairedId, FAssetDependency(MakePackageId(PlainPkg), false));

		Collection.Canonicalize();

		const int32 CountBefore = Collection.GetAssetCount();
		const TSharedPtr<FIoStoreAssetInfo> CanonicalBefore = Collection.FindAssetByPackageId(PairedId);

		TSharedRef<const FLoadedAssetView> View = MakeShared<const FLoadedAssetView>(MoveTemp(Collection));

		// Every container the interface exposes has to survive the move, not just the asset
		// array: a view missing one map would answer most questions correctly and fail only on
		// the feature that uses that map.
		Result.Report(TEXT("View holds every asset the collection did"),
			View->GetAssetCount() == CountBefore,
			FString::Printf(TEXT("before %d, after %d"), CountBefore, View->GetAssetCount()));

		Result.Report(TEXT("View resolves the same canonical asset by package id"),
			View->FindAssetByPackageId(PairedId) == CanonicalBefore,
			TEXT("package id lookup disagrees with the collection"));

		Result.Report(TEXT("View resolves by chunk id"),
			View->FindAssetByChunkId(MakeChunkId(PairedPkg)) == CanonicalBefore,
			TEXT("chunk id lookup returned a different asset"));

		Result.Report(TEXT("View kept the referencer edges"),
			View->GetReferencersFor(PairedId).Num() == 1,
			FString::Printf(TEXT("got %d"), View->GetReferencersFor(PairedId).Num()));

		// ContainerChunkMaps is the one only the variant tie-breaker reads, so this is what
		// catches it being left behind in the move.
		const TSharedPtr<FIoStoreAssetInfo> AsOnDemand =
			View->ResolvePreferredVariant(CanonicalBefore, EContainerVariantPreference::OnDemandToc);
		Result.Report(TEXT("View resolves the .uondemandtoc twin"),
			AsOnDemand.IsValid() && AsOnDemand->ContainerName == TEXT("pakchunk1-WindowsClient.uondemandtoc"),
			AsOnDemand.IsValid() ? AsOnDemand->ContainerName : TEXT("null"));

		// The source was moved from, so the loader must not publish it again -- it allocates a
		// fresh collection for the next load. Asserted because an emptied-but-reused collection
		// would silently produce a build that looks loaded and contains nothing.
		Result.Report(TEXT("Moved-from collection is left empty"),
			Collection.GetAssetCount() == 0,
			FString::Printf(TEXT("got %d"), Collection.GetAssetCount()));

		// What the split is for: whatever the next load does to the collection, a consumer still
		// holding this view keeps the graph it was handed. The collection is already empty
		// after the move, so loading into it again is exactly what the next load does.
		TArray<TSharedPtr<FIoStoreAssetInfo>> ReloadAssets;
		ReloadAssets.Add(MakeAsset(0x4002, TEXT("pakchunk9-WindowsClient.utoc"), 30, 30));
		RegisterContainer(Collection, TEXT("pakchunk9-WindowsClient.utoc"), MoveTemp(ReloadAssets));
		Collection.Canonicalize();

		Result.Report(TEXT("Published view is unaffected by a reload into the collection"),
			View->GetAssetCount() == CountBefore && View->FindAssetByPackageId(PairedId) == CanonicalBefore,
			FString::Printf(TEXT("view now reports %d assets"), View->GetAssetCount()));

		// The pre-load placeholder. Callers get a real graph that answers everything with
		// nothing, rather than a null they each have to remember to check.
		TSharedRef<const FLoadedAssetView> EmptyView = FLoadedAssetView::Empty();
		Result.Report(TEXT("The empty view is usable and empty"),
			EmptyView->GetAssetCount() == 0
				&& !EmptyView->FindAssetByPackageId(PairedId).IsValid()
				&& EmptyView->GetReferencersFor(PairedId).Num() == 0,
			TEXT("the empty view answered something"));
	}

	static void RunChunkIdPackageIdTest(FTestResult& Result)
	{
		UE_LOGF(LogAssetCollectionTest, Display, "--- Test: package ids from chunk ids when no header is readable ---");

		FAssetCollection Collection;
		constexpr uint64 PackageIdValue = 0x0007410F'1567FADCULL;

		TSharedPtr<FIoStoreAssetInfo> Package = MakeShared<FIoStoreAssetInfo>();
		Package->ChunkId = MakeChunkId(PackageIdValue);
		Package->ContainerName = TEXT("pakchunk100-WindowsClient.utoc");

		TSharedPtr<FIoStoreAssetInfo> Other = MakeShared<FIoStoreAssetInfo>();
		Other->ChunkId = CreateIoChunkId(PackageIdValue, 0, EIoChunkType::BulkData);
		Other->ContainerName = Package->ContainerName;

		TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> ChunkMap;
		ChunkMap.Add(Package->ChunkId, Package);
		ChunkMap.Add(Other->ChunkId, Other);
		TArray<TSharedPtr<FIoStoreAssetInfo>> Assets = { Package, Other };
		Collection.RegisterContainerAssets(Package->ContainerName, MoveTemp(Assets), ChunkMap);

		const int32 Assigned = Collection.AssignPackageIdsFromChunkIds(ChunkMap);
		Collection.Canonicalize();

		Result.Report(TEXT("Package-data chunk gets the package id from its chunk id"),
			Assigned == 1 && Package->PackageId == MakePackageId(PackageIdValue),
			FString::Printf(TEXT("assigned %d, package id %llu"), Assigned, Package->PackageId.Value()));
		Result.Report(TEXT("Other chunk types are left without a package id"),
			!Other->PackageId.IsValid(), TEXT("a non package-data chunk was given a package id"));
		Result.Report(TEXT("The package id resolves to its asset"),
			FindCanonicalAsset(Collection, PackageIdValue) == Package, TEXT("lookup by package id missed"));

		// A header-backed twin in a later-sorting container must still win the canonical collapse.
		TSharedPtr<FIoStoreAssetInfo> Backed = MakeAsset(PackageIdValue, TEXT("pakchunk100-WindowsClient.uondemandtoc"), 10, 10);
		Backed->HardDependencies.Add(FAssetDependency(MakePackageId(1), false));
		TSharedPtr<FIoStoreAssetInfo> Headerless = MakeShared<FIoStoreAssetInfo>();
		Headerless->ChunkId = Backed->ChunkId;
		Headerless->ContainerName = TEXT("pakchunk100-WindowsClient.utoc");
		TSharedPtr<FIoStoreAssetInfo> Optional = MakeShared<FIoStoreAssetInfo>();
		Optional->ChunkId = CreateIoChunkId(PackageIdValue, 1, EIoChunkType::ExportBundleData);
		Optional->ContainerName = Headerless->ContainerName;

		FAssetCollection TwinCollection;
		RegisterContainer(TwinCollection, Backed->ContainerName, { Backed });
		TMap<FIoChunkId, TSharedPtr<FIoStoreAssetInfo>> TwinMap;
		TwinMap.Add(Headerless->ChunkId, Headerless);
		TwinMap.Add(Optional->ChunkId, Optional);
		TArray<TSharedPtr<FIoStoreAssetInfo>> TwinAssets = { Headerless, Optional };
		TwinCollection.RegisterContainerAssets(Headerless->ContainerName, MoveTemp(TwinAssets), TwinMap);
		TwinCollection.AssignPackageIdsFromChunkIds(TwinMap);
		TwinCollection.Canonicalize();

		Result.Report(TEXT("A header-backed twin wins over a chunk-id-derived entry"),
			FindCanonicalAsset(TwinCollection, PackageIdValue) == Backed, TEXT("the headerless entry replaced the one with dependencies"));
		Result.Report(TEXT("An optional segment is not given the package id"),
			!Optional->PackageId.IsValid(), TEXT("an optional segment was treated as the package"));
		Result.Report(TEXT("A derived package id also sets the package name"),
			Package->PackageName == LexToString(MakePackageId(PackageIdValue)), TEXT("package name left empty"));
	}
} // namespace AssetCollectionTest

bool RunTestAssetCollectionUnit()
{
	UE_LOGF(LogAssetCollectionTest, Display, "========================================");
	UE_LOGF(LogAssetCollectionTest, Display, "FAssetCollection unit tests");
	UE_LOGF(LogAssetCollectionTest, Display, "========================================");

	AssetCollectionTest::FTestResult Result;

	AssetCollectionTest::RunCanonicalizeTest(Result);
	AssetCollectionTest::RunSameContainerInclusiveSizeTest(Result);
	AssetCollectionTest::RunCrossContainerFallbackTest(Result);
	AssetCollectionTest::RunVariantResolveTest(Result);
	AssetCollectionTest::RunReferencerDedupeTest(Result);
	AssetCollectionTest::RunLoadedViewTest(Result);
	AssetCollectionTest::RunChunkIdPackageIdTest(Result);

	UE_LOGF(LogAssetCollectionTest, Display, "========================================");
	UE_LOGF(LogAssetCollectionTest, Display, "Summary: %d passed, %d failed", Result.NumPassed, Result.NumFailed);
	UE_LOGF(LogAssetCollectionTest, Display, "========================================");
	return Result.NumFailed == 0;
}
