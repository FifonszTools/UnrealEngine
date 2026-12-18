// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringFwd.h"
#include "Containers/UnrealString.h"
#include "Containers/Utf8String.h"
#include "HAL/Platform.h"
#include "IO/PackageId.h"
#include "UObject/NameTypes.h"

#define UE_API VERSEIOSTOREGRAPH_API

class FCbFieldView;
class FCbObjectView;
class FCbWriter;

namespace UE::Verse::IoStore
{

class FReferenceId;

/**
 * One Verse definition, and what it references: directly, or through private definitions that were inlined.
 */
struct FGraphNode
{
	/** Token package ID of this definition, from FReferenceId::CalculateReferenceOnlyPackageId. Listed in DebugPaths. */
	FPackageId Id;

	/** FPackageId::FromName of the cooked packages of the assets this node uses. */
	TArray<FPackageId> AssetPackages;

	/**
	 * Token IDs of the definitions this node calls or imports. The stored graph leaves out imports of definitions the
	 * base game provides, since no container of the DLC holds a node for them.
	 */
	TArray<FPackageId> Dependencies;
};

/**
 * The nodes of one Verse package's definitions, and the cooked package that Verse package compiles to.
 */
struct FGraphPackage
{
	/**
	 * FPackageId::FromName of the cooked package the Verse package compiles to (/<plugin>/_Verse or
	 * /<plugin>/_Verse/Assets).
	 */
	FPackageId CookedPackageId;

	TArray<FGraphNode> Nodes;
};

/**
 * Intermediate representation of Verse asset reference graph handed off by cook to UnrealPak because only cook has
 * access to the original graph but only UnrealPak can write those dependencies into an IO header.
 *
 * Optimization for IO Store is done at this stage: *this* graph names everything by package ID rather than by
 * path.  Cook artifact thus not bigger than strictly necessary.
 */
struct FGraph
{
	/**
	 * Bump when the meaning of existing fields changes. Readers reject a version they do not know rather than reading a
	 * subset.  Adding a new field within a version is fine: unknown fields are skipped.
	 */
	static constexpr int32 CurrentVersion = 1;

	/** One entry per Verse package with at least one node. */
	TArray<FGraphPackage> Packages;

	/**
	 * Token ID -> FReferenceId's canonical path. For consumers, diagnostics only (dropping it must degrade log messages to
	 * bare hex IDs and change nothing else). For the producer, also what AddDefinition checks hash collisions against.
	 */
	TMap<FPackageId, FUtf8String> DebugPaths;

	/** The canonical Verse path DebugPaths holds for an ID, or an empty string if it has none. */
	UE_API const FUtf8String& DescribeId(FPackageId Id) const;

	bool IsEmpty() const
	{
		return Packages.IsEmpty();
	}

	int32 NumNodes() const
	{
		int32 Num = 0;
		for (const FGraphPackage& Package : Packages)
		{
			Num += Package.Nodes.Num();
		}
		return Num;
	}

	int32 NumEdges() const
	{
		int32 Num = 0;
		for (const FGraphPackage& Package : Packages)
		{
			for (const FGraphNode& Node : Package.Nodes)
			{
				Num += Node.AssetPackages.Num() + Node.Dependencies.Num();
			}
		}
		return Num;
	}

	/**
	 * Interns a definition: derives its token ID and records its canonical path in DebugPaths, once per distinct
	 * definition however many nodes and edges name it. This is the only place the producer turns a path into an ID.
	 *
	 * Returns false and fills OutError if the ID is already recorded for a different canonical path - a hash
	 * collision, which no consumer could detect: the container's Verse subgraph would silently join two unrelated
	 * definitions.
	 */
	UE_API bool AddDefinition(const FReferenceId& Path, FPackageId& OutId, FString& OutError);

	/**
	 * Serialises the graph as a compact binary object, always at CurrentVersion. Nodes are written sorted by ID and each
	 * node's references sorted too, so the bytes depend only on the graph's contents, never on the order it was built in.
	 */
	UE_API void Save(FCbWriter& Writer) const;

	/**
	 * Writes a tombstone in place of a graph.  The oplog cannot delete an op, only supersede it.
	 */
	UE_API static void SaveAbsent(FCbWriter& Writer, FStringView Reason);

	/**
	 * True if Object is a tombstone SaveAbsent wrote, with its reason in OutReason. A tombstone is the producer saying
	 * it deliberately stored no graph, so unlike a graph Load rejects it is not a sign of lost edges.
	 */
	UE_API static bool IsAbsent(const FCbObjectView& Object, FString& OutReason);

	/** Writes the graph to a file, creating intermediate directories. */
	UE_API bool SaveToFile(const FString& FilePath, FString& OutError) const;

	/**
	 * Parses a graph object, replacing OutGraph's contents. Returns false and fills OutError on an unknown version or a
	 * malformed field, leaving OutGraph unchanged.
	 */
	UE_API static bool Load(const FCbObjectView& Object, FGraph& OutGraph, FString& OutError);

	/**
	 * Reads a graph file, replacing OutGraph's contents. Returns false and fills OutError if it is missing or unreadable,
	 * leaving OutGraph unchanged.
	 */
	UE_API static bool LoadFromFile(const FString& FilePath, FGraph& OutGraph, FString& OutError);

	/**
	 * The key the graph is stored under in the cook's oplog (IPackageWriter::AppendOp): "Verse.ReferenceGraph" for a
	 * base-game cook, "Verse.ReferenceGraph.<DlcName>" for a GFP. One definition, shared by the producer and the
	 * consumer, so the two cannot drift.
	 */
	UE_API static FName GetOplogKey(FStringView DlcName);
};

} // namespace UE::Verse::IoStore

#undef UE_API
