// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/TypeHash.h"
#include "UObject/NameTypes.h"
#include "uLang/Common/Text/UTF8String.h"
#include "VerseAssetUsageIndex.h"

struct FSoftObjectPath;

namespace UE::VersePackage
{

/**
 * Identifies a definition across packages: the package's Verse name plus the definition's path within it.
 */
class FAssetUsageNodeKey
{
public:
	FAssetUsageNodeKey() = default;
	FAssetUsageNodeKey(FName InPackage, uLang::CUTF8String InPath)
		: Package(InPackage)
		, Path(MoveTemp(InPath))
	{
	}

	FName GetPackage() const
	{
		return Package;
	}

	const uLang::CUTF8String& GetPath() const
	{
		return Path;
	}

	bool operator==(const FAssetUsageNodeKey& Other) const
	{
		return Package == Other.Package && Path == Other.Path;
	}

	friend uint32 GetTypeHash(const FAssetUsageNodeKey& Key)
	{
		return HashCombine(GetTypeHash(Key.Package), GetTypeHash(Key.Path));
	}

private:
	FName Package;
	uLang::CUTF8String Path;
};

/**
 * What one compile of a Verse package recorded about its asset usage.  Node per pathable definition, each indicating
 * which soft-object paths it can load and which other nodes it can invoke.
 *
 * Immutable: a later compile of the package records a new graph rather than changing this one.
 */
class IAssetUsageGraph
{
public:
	/**
	 * The soft object paths the package's code names, distinct and in lexical order.
	 * Paths from the same UPackage are consecutive.
	 */
	virtual const FSoftObjectPath& GetSoftObjectPath(FSoftObjectPathIndex Path) const = 0;
	virtual int32 NumSoftObjectPaths() const = 0;

	/** The foreign (from other packages) definitions that this graph references. */
	virtual int32 NumImports() const = 0;
	virtual const FAssetUsageNodeKey& GetImport(FAssetUsageImportIndex Import) const = 0;

	virtual int32 NumNodes() const = 0;

	/** Every node-index, ascending. */
	TIndexRange<FAssetUsageNodeIndex> GetNodeIndices() const
	{
		return TIndexRange<FAssetUsageNodeIndex>(NumNodes());
	}

	/** The node-index of the definition at VersePath, or an invalid one if the compile recorded none. */
	virtual FAssetUsageNodeIndex FindNode(const uLang::CUTF8String& VersePath) const = 0;

	/** The definition's package-relative path ("module.class.Function").  Empty for the package root. */
	virtual const uLang::CUTF8String& GetVersePath(FAssetUsageNodeIndex Node) const = 0;

	/**
	 * Verse path of the nearest enclosing class: a class's own path, its member's class, or empty for other
	 * module-level definitions.
	 */
	virtual const uLang::CUTF8String& GetParentClass(FAssetUsageNodeIndex Node) const = 0;

	/** Soft object paths that can be loaded by the given node, as ascending path indices. */
	virtual TConstArrayView<FSoftObjectPathIndex> GetAssets(FAssetUsageNodeIndex Node) const = 0;
 
	/** Nodes of this graph that the given node might invoke, distinct and ascending. */
	virtual TConstArrayView<FAssetUsageNodeIndex> GetCalls(FAssetUsageNodeIndex Node) const = 0;

	/** The foreign (from other packages) definitions that the given node might invoke. */
	virtual TConstArrayView<FAssetUsageImportIndex> GetImports(FAssetUsageNodeIndex Node) const = 0;

	/** True == no other package can import the node. */
	virtual bool IsPackagePrivate(FAssetUsageNodeIndex Node) const = 0;

protected:
	IAssetUsageGraph() = default;
	IAssetUsageGraph(const IAssetUsageGraph&) = default;
	IAssetUsageGraph(IAssetUsageGraph&&) = default;
	IAssetUsageGraph& operator=(const IAssetUsageGraph&) = default;
	IAssetUsageGraph& operator=(IAssetUsageGraph&&) = default;

	/** Never deleted through the interface: a TSharedPtr to it deletes the graph as the type it was made as. */
	~IAssetUsageGraph() = default;
};

} // namespace UE::VersePackage
