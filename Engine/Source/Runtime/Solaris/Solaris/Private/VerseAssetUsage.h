// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Concepts/Invocable.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "IVerseAssetUsageGraph.h"
#include "Misc/TVariant.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/PrimaryAssetId.h"
#include "UObject/SoftObjectPath.h"
#include "uLang/Common/Text/UTF8String.h"
#include "VersePackageSet.h"

namespace UE::VersePackage
{

/**
 * The soft object paths named by one Verse package's code, sorted so that
 * - they can be referenced by stable index
 * - they are both compact and fast to search
 *
 * This is an implementation detail of FCompiledPackageRegistry.
 */
class FSoftObjectPaths
{
public:
	FSoftObjectPaths() = default;
	FSoftObjectPaths(FSoftObjectPaths&&) = default;
	FSoftObjectPaths& operator=(FSoftObjectPaths&&) = default;

	/** Takes ownership of a set of unique paths and sorts them. */
	explicit FSoftObjectPaths(TArray<FSoftObjectPath>&& UniquePaths);

	int32 Num() const
	{
		return Paths.Num();
	}

	bool IsEmpty() const
	{
		return Paths.IsEmpty();
	}

	const FSoftObjectPath& GetPath(FSoftObjectPathIndex Index) const
	{
		return Paths[Index.AsInteger()];
	}

	/** Index of the path, or an invalid one.  Binary search. */
	FSoftObjectPathIndex IndexOf(const FSoftObjectPath& Path) const;

	/** Visits the path at each of Indices, in the order given. */
	template <UE::CInvocable<const FSoftObjectPath&> VisitorType>
	void ForEach(TConstArrayView<FSoftObjectPathIndex> Indices, VisitorType&& Visitor) const
	{
		for (const FSoftObjectPathIndex Index : Indices)
		{
			Visitor(GetPath(Index));
		}
	}

	/** Visits every path in lexical order, optionally only those set in Mask (which must be Num() bits long). */
	void ForEachSoftObjectPath(TFunctionRef<void(const FSoftObjectPath&)> Visitor, const TBitArray<>* Mask = nullptr) const;

	/** Whether any path belongs to the given UPackage, optionally only those set in Mask.  Binary search. */
	bool ContainsPackage(FName AssetPackageName, const TBitArray<>* Mask = nullptr) const;

private:
	// Sorted by FSoftObjectPathLexicalLess.
	TArray<FSoftObjectPath> Paths;
};

/** Bit array annotated with the total number of ones/trues. */
class FBitArrayWithNum
{
public:
	explicit FBitArrayWithNum(TBitArray<>&& InMask)
		: Mask(MoveTemp(InMask))
		, NumUsed(Mask.CountSetBits())
	{
	}

	const TBitArray<>& GetMask() const
	{
		return Mask;
	}

	int32 Num() const
	{
		return NumUsed;
	}

private:
	// Bit per index of the package's FSoftObjectPaths
	TBitArray<> Mask;
	int32 NumUsed;
};

/**
 * One cached answer to "which soft object paths does root set X reach?", across every package.
 *
 * This is an implementation detail of FCompiledPackageRegistry.
 */
class FReachabilityCache
{
public:
	/** Masks: by package, a bit per index of its FSoftObjectPaths; packages with no bit set may be omitted. */
	FReachabilityCache(FPackageSet&& InRoots, TSet<FName>&& InTraversedPackages, TMap<FName, TBitArray<>>&& Masks);

	const FPackageSet& GetRoots() const
	{
		return Roots;
	}

	bool DependsOnPackage(FName Package) const
	{
		return TraversedPackages.Contains(Package);
	}

	/** Null if the roots reach none of the package's paths. */
	const FBitArrayWithNum* FindUsed(FName Package) const
	{
		return UsesPerPackage.Find(Package);
	}

	/** Only the packages the roots reach at least one path of. */
	const TMap<FName, FBitArrayWithNum>& GetUsesPerPackage() const
	{
		return UsesPerPackage;
	}

private:
	FPackageSet Roots;
	// Every package the traversal passed through, including Roots, and the targets of dangling edges.  Recompiling
	// any of these can change transitive conclusions, must invalidate this record.  A package outside this set cannot
	// be reached from Roots until one inside it changes, so its absence from UsedByPackage stays correct.
	TSet<FName> TraversedPackages;

	/** Which assets this root-set uses, keyed by Verse Package name. */
	TMap<FName, FBitArrayWithNum> UsesPerPackage;
};

/**
 * A package's soft object paths as seen from one root set.  The enumerator that consumers outside
 * FCompiledPackageRegistry actually use.
 *
 * Valid until the next Verse build.
 */
class FSoftObjectPathsView
{
public:
	/** Every path of the package, unfiltered. */
	explicit FSoftObjectPathsView(const FSoftObjectPaths& InPaths)
		: Paths(&InPaths)
		, Used(nullptr)
		, bFiltered(false)
	{
	}

	/** Only the paths in Used; null meaning none of them. */
	FSoftObjectPathsView(const FSoftObjectPaths& InPaths, const FBitArrayWithNum* InUsed)
		: Paths(&InPaths)
		, Used(InUsed)
		, bFiltered(true)
	{
	}

	int32 Num() const
	{
		if (!bFiltered)
		{
			return Paths->Num();
		}
		return Used ? Used->Num() : 0;
	}

	bool IsEmpty() const
	{
		return Num() == 0;
	}

	void ForEachSoftObjectPath(TFunctionRef<void(const FSoftObjectPath&)> Visitor) const
	{
		if (!bFiltered || Used)
		{
			Paths->ForEachSoftObjectPath(Visitor, Used ? &Used->GetMask() : nullptr);
		}
	}

	bool ContainsPackage(FName AssetPackageName) const
	{
		return (!bFiltered || Used) && Paths->ContainsPackage(AssetPackageName, Used ? &Used->GetMask() : nullptr);
	}

private:
	const FSoftObjectPaths* Paths;
	const FBitArrayWithNum* Used;
	bool bFiltered;
};

/**
 * One pathable definition's direct asset usage, and relationships through which assets can be used or owned
 * transitively.
 * 
 * Pathable definitions are functions, data, classes and type aliases whose enclosing scopes are all modules or classes;
 * definitions that are nested inside function bodies do not get their own nodes.
 */
class FAssetUsageNode
{
public:
	FAssetUsageNode() = default;

	/**
	 * Item definitions named inside this `@preload` class, in one of two forms:
	 * - As compiled: indices into the owning package's paths (a subset of GetAssets()'s targets, recorded on the
	 *   class's node). Resolving them costs an AssetRegistry lookup per path, so that waits until the preloads are
	 *   asked for, and then upgrades the node in place (UpgradePreloads).
	 * - Resolved: primary asset ids, either upgraded as above or rebuilt from a cooked digest.
	 */
	using FPreloads = TVariant<TArray<FSoftObjectPathIndex>, TArray<FPrimaryAssetId>>;

	/** Construct a node recorded by compiling the package's source. */
	FAssetUsageNode(TArray<FSoftObjectPathIndex>&& InAssets, TArray<FAssetUsageNodeIndex>&& InCalls,
		TArray<FAssetUsageImportIndex>&& InImports, uLang::CUTF8String&& InParentClass,
		TArray<FSoftObjectPathIndex>&& InPreloadAssets)
		: Assets(MoveTemp(InAssets))
		, Calls(MoveTemp(InCalls))
		, Imports(MoveTemp(InImports))
		, ParentClass(MoveTemp(InParentClass))
		, Preloads(TInPlaceType<TArray<FSoftObjectPathIndex>>(), MoveTemp(InPreloadAssets))
	{
	}

	/** Construct a node rebuilt from a cooked digest: no edges or paths, only preloads. */
	explicit FAssetUsageNode(TArray<FPrimaryAssetId>&& InResolvedPreloads)
		: Preloads(TInPlaceType<TArray<FPrimaryAssetId>>(), MoveTemp(InResolvedPreloads))
	{
	}

	/** Assets named immediately within this node.  Ascending indices into the owning package's FSoftObjectPaths. */
	TConstArrayView<FSoftObjectPathIndex> GetAssets() const
	{
		return Assets;
	}

	/** Definitions this one references within the same package (see IAssetUsageGraph::GetCalls). */
	TConstArrayView<FAssetUsageNodeIndex> GetCalls() const
	{
		return Calls;
	}

	/** Definitions this one references in other packages: ascending indices into the owning graph's imports. */
	TConstArrayView<FAssetUsageImportIndex> GetImports() const
	{
		return Imports;
	}

	/**
	 * Verse path of the nearest enclosing class: a class's own path, its member's class, or empty for other
	 * module-level definitions.
	 */
	const uLang::CUTF8String& GetParentClass() const
	{
		return ParentClass;
	}

	const FPreloads& GetPreloads() const
	{
		return Preloads;
	}

	/** Replaces the preloads' indices with the primary asset ids every one of them resolved to. */
	void UpgradePreloads(TArray<FPrimaryAssetId>&& ResolvedPreloads) const
	{
		check(Preloads.IsType<TArray<FSoftObjectPathIndex>>());
		Preloads.Emplace<TArray<FPrimaryAssetId>>(MoveTemp(ResolvedPreloads));
	}

private:
	TArray<FSoftObjectPathIndex> Assets;
	TArray<FAssetUsageNodeIndex> Calls;
	TArray<FAssetUsageImportIndex> Imports;
	uLang::CUTF8String ParentClass;

	/** Mutable: the upgrade changes how the preloads are held, not which assets the compile recorded. */
	mutable FPreloads Preloads;
};

/**
 * All of one package's usage nodes, keyed by the definition's verse path.  Built by adding unique keys to an empty
 * map, so its slots have no holes: a node's slot (FSetElementId) is its node index.
 */
using FAssetUsageNodeMap = TMap<uLang::CUTF8String, FAssetUsageNode>;

/**
 * Everything one compile of a package records about its asset usage.  Final, so that the registry's own calls through
 * IAssetUsageGraph's accessors are not virtual.
 */
class FAssetUsageGraph final : public IAssetUsageGraph
{
public:
	FAssetUsageGraph() = default;

	/** InImports are distinct, and InPackagePrivateNodes has a bit per node. */
	FAssetUsageGraph(FSoftObjectPaths&& InSoftObjectPaths, TIndexedArray<FAssetUsageImportIndex,
		FAssetUsageNodeKey>&& InImports, FAssetUsageNodeMap&& InNodes,
		TIndexedBitArray<FAssetUsageNodeIndex>&& InPackagePrivateNodes)
		: SoftObjectPaths(MoveTemp(InSoftObjectPaths))
		, Imports(MoveTemp(InImports))
		, Nodes(MoveTemp(InNodes))
		, PackagePrivateNodes(MoveTemp(InPackagePrivateNodes))
	{
		checkf(Nodes.Num() == Nodes.GetMaxIndex(), TEXT("Node indices are map slots, so the map must have no holes."));
		check(PackagePrivateNodes.Num() == Nodes.Num());
	}

	const FSoftObjectPaths& GetSoftObjectPaths() const
	{
		return SoftObjectPaths;
	}

	/** Iterates in node index order. */
	const FAssetUsageNodeMap& GetNodes() const
	{
		return Nodes;
	}

	const FAssetUsageNode& GetNode(FAssetUsageNodeIndex Node) const
	{
		return GetPair(Node).Value;
	}

	//~ Begin IAssetUsageGraph interface
	virtual int32 NumSoftObjectPaths() const override
	{
		return SoftObjectPaths.Num();
	}

	virtual const FSoftObjectPath& GetSoftObjectPath(FSoftObjectPathIndex Path) const override
	{
		return SoftObjectPaths.GetPath(Path);
	}

	virtual int32 NumImports() const override
	{
		return Imports.Num();
	}

	virtual const FAssetUsageNodeKey& GetImport(FAssetUsageImportIndex Import) const override
	{
		return Imports[Import];
	}

	virtual int32 NumNodes() const override
	{
		return Nodes.Num();
	}

	virtual FAssetUsageNodeIndex FindNode(const uLang::CUTF8String& VersePath) const override
	{
		// An invalid slot is INDEX_NONE, which is also the invalid node index.
		return FAssetUsageNodeIndex(Nodes.FindId(VersePath).AsInteger());
	}

	virtual const uLang::CUTF8String& GetVersePath(FAssetUsageNodeIndex Node) const override
	{
		return GetPair(Node).Key;
	}

	virtual const uLang::CUTF8String& GetParentClass(FAssetUsageNodeIndex Node) const override
	{
		return GetNode(Node).GetParentClass();
	}

	virtual TConstArrayView<FSoftObjectPathIndex> GetAssets(FAssetUsageNodeIndex Node) const override
	{
		return GetNode(Node).GetAssets();
	}

	virtual TConstArrayView<FAssetUsageNodeIndex> GetCalls(FAssetUsageNodeIndex Node) const override
	{
		return GetNode(Node).GetCalls();
	}

	virtual TConstArrayView<FAssetUsageImportIndex> GetImports(FAssetUsageNodeIndex Node) const override
	{
		return GetNode(Node).GetImports();
	}

	virtual bool IsPackagePrivate(FAssetUsageNodeIndex Node) const override
	{
		return PackagePrivateNodes[Node];
	}
	//~ End IAssetUsageGraph interface

private:
	/** The one place a node index becomes a map slot. */
	const FAssetUsageNodeMap::ElementType& GetPair(FAssetUsageNodeIndex Node) const
	{
		return Nodes.Get(FSetElementId::FromInteger(Node.AsInteger()));
	}

	FSoftObjectPaths SoftObjectPaths;
	TIndexedArray<FAssetUsageImportIndex, FAssetUsageNodeKey> Imports;
	FAssetUsageNodeMap Nodes;
	TIndexedBitArray<FAssetUsageNodeIndex> PackagePrivateNodes;
};

} // namespace UE::VersePackage
