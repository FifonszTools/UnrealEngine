// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseIoGraphInjector.h"

#include "Containers/Set.h"
#include "IO/PackageId.h"
#include "Misc/StringBuilder.h"
#include "VerseClassReferenceAttachment.h"
#include "VerseIoStoreGraphLog.h"

namespace UE::Verse::IoStore
{

namespace
{

/**
 * Adds Package's nodes to Editor's container, and removes the corresponding soft-refs from that coarse Verse UPackage.
 */
void InjectPackage(IIoStoreReferenceEditor& Editor, const FGraphPackage& Package)
{
	const TConstArrayView<FPackageId> SoftReferences = *Editor.GetSoftReferences(Package.CookedPackageId);
	const int32 NumBefore = SoftReferences.Num();
	// The Verse graph might still reference assets that the cooker decided to omit.  We must follow suit.
	const TSet<FPackageId> KeptAssets(SoftReferences);

	TArray<FPackageId> RefOnlyPackageDeps;
	TArray<FPackageId> AssetDepsBeingMoved;
	int32 NumAssetRefsDropped = 0;
	Editor.ReserveReferenceOnlyPackages(Package.Nodes.Num());
	for (const FGraphNode& Node : Package.Nodes)
	{
		RefOnlyPackageDeps.Reset();
		for (const FPackageId Asset : Node.AssetPackages)
		{
			// The package's own references vouch for assets of other builds, such as the base game's.  They cannot
			// vouch for a redirector: the cook's save rewrites a path to one into its destination's, so the package
			// never references the redirector that a redirector alias's node names.  Having been cooked vouches for it.
			if (KeptAssets.Contains(Asset) || Editor.IsCookedPackage(Asset))
			{
				RefOnlyPackageDeps.Add(Asset);
				// Duplicates across nodes are fine, and so are assets the package does not reference.
				AssetDepsBeingMoved.Add(Asset);
			}
			else
			{
				++NumAssetRefsDropped;
			}
		}
		RefOnlyPackageDeps.Append(Node.Dependencies);
		// Injected even if every asset was dropped: other nodes reach their dependencies through it.
		Editor.AddReferenceOnlyPackage(Node.Id, RefOnlyPackageDeps);
	}

	// Now that the granular reference-only graph references these assets, the coarse UPackage no longer needs to.
	Editor.RemoveSoftReferences(Package.CookedPackageId, AssetDepsBeingMoved);
	const int32 NumAfter = Editor.GetSoftReferences(Package.CookedPackageId)->Num();

	// Both counts, because "the cook wrote no soft references from this package" and "it wrote them and the graph
	// accounts for none" are different faults that otherwise look the same. The dropped count is the graph's references
	// to assets the cook left out.
	UE_LOGF(LogVerseIoStoreGraph, Log,
		"Container '%ls' holds Verse cooked package 0x%016llX: injected %d reference-only node(s), removed %d of the "
		"package's %d soft reference(s) as used by them, and dropped %d node asset reference(s) to assets that the "
		"package does not reference and this build did not cook.",
		*Editor.GetContainerName().ToString(), Package.CookedPackageId.Value(), Package.Nodes.Num(),
		NumBefore - NumAfter, NumBefore, NumAssetRefsDropped);
}

/**
 * Realizes asset->verse references that were recorded by FVerseClassReferenceCookArtifact.
 */
void InjectClassReferences(IIoStoreReferenceEditor& Editor)
{
	int32 NumPackagesWithReferences = 0;
	int32 NumReferencesInjected = 0;
	int32 NumMalformedAttachments = 0;
	TArray<FPackageId> NodeIds;

	Editor.EnumerateOplogAttachments(GetVerseClassReferenceAttachmentKey(),
		[&](const FPackageId PackageId, const FCbObject& Attachment)
		{
			if (!DecodeVerseClassReferenceAttachment(Attachment, NodeIds))
			{
				++NumMalformedAttachments;
				UE_LOGF(LogVerseIoStoreGraph, Warning,
					"Container '%ls': package 0x%016llX has a malformed '%ls' attachment, so its Verse class references"
					" are lost.",
					*Editor.GetContainerName().ToString(), PackageId.Value(),
					*WriteToString<32>(GetVerseClassReferenceAttachmentKey()));
				return true;
			}
			if (NodeIds.IsEmpty())
			{
				return true;
			}

			Editor.AddSoftReferences(PackageId, NodeIds);
			++NumPackagesWithReferences;
			NumReferencesInjected += NodeIds.Num();

			// Hex only: the cook log names each class next to its ID.
			for (const FPackageId NodeId : NodeIds)
			{
				UE_LOGF(LogVerseIoStoreGraph, Verbose,
					"Container '%ls': package 0x%016llX references Verse class or member function node 0x%016llX.",
					*Editor.GetContainerName().ToString(), PackageId.Value(), NodeId.Value());
			}
			return true;
		});

	UE_LOGF(LogVerseIoStoreGraph, Log,
		"Container '%ls': injected %d reference(s) to other projects' Verse classes and their member functions from %d "
		"package(s); %d '%ls' attachment(s) were malformed.",
		*Editor.GetContainerName().ToString(), NumReferencesInjected, NumPackagesWithReferences,
		NumMalformedAttachments, *WriteToString<32>(GetVerseClassReferenceAttachmentKey()));
}

} // namespace

void FGraphInjector::GetRequiredOplogAttachmentKeys(TArray<FUtf8String>& OutKeys) const
{
	// Asked while the arguments are parsed, before any graph is read.
	OutKeys.Emplace(GetVerseClassReferenceAttachmentKey());
}

void FGraphInjector::GetRequiredOplogOpKeys(FStringView DlcName, TArray<FUtf8String>& OutKeys) const
{
	OutKeys.Emplace(WriteToUtf8String<256>(FGraph::GetOplogKey(DlcName)).ToView());
}

FGraphInjector::~FGraphInjector()
{
	for (const FGraphPackage& Package : Graph.Packages)
	{
		UE_LOGF(LogVerseIoStoreGraph, Warning,
			"No container this run built holds Verse cooked package 0x%016llX, so its %d reference graph node(s) were "
			"not injected.",
			Package.CookedPackageId.Value(), Package.Nodes.Num());
	}
}

void FGraphInjector::LoadVerseGraph(IIoStoreReferenceEditor& Editor)
{
	if (bLoadAttempted)
	{
		return;
	}
	bLoadAttempted = true;

	const FName OpKey = FGraph::GetOplogKey(Editor.GetDlcName());
	const FCbObject& Op = Editor.GetOplogOp(WriteToUtf8String<256>(OpKey).ToView());
	if (!Op)
	{
		UE_LOGF(LogVerseIoStoreGraph, Log,
			"No Verse reference graph op '%ls' in the oplog; no reference-only nodes will be injected.",
			*OpKey.ToString());
		return;
	}

	FString Error;
	if (FGraph::IsAbsent(Op, Error))
	{
		UE_LOGF(LogVerseIoStoreGraph, Warning,
			"The cook stored no Verse reference graph as '%ls' (%ls); no reference-only nodes will be injected.",
			*OpKey.ToString(), *Error);
		return;
	}

	if (!FGraph::Load(Op, Graph, Error))
	{
		UE_LOGF(LogVerseIoStoreGraph, Fatal, "Failed to read Verse reference graph op '%ls': %ls",
			*OpKey.ToString(), *Error);
		return;
	}

	UE_LOGF(LogVerseIoStoreGraph, Display, "Read Verse reference graph op '%ls' (%d node(s) in %d Verse package(s)).",
		*OpKey.ToString(), Graph.NumNodes(), Graph.Packages.Num());
}

// Called once per container
void FGraphInjector::PostprocessGraph(IIoStoreReferenceEditor& Editor)
{
	LoadVerseGraph(Editor);

	// Each package's nodes go in the container that holds the cooked package its Verse package compiles to, so where a
	// node ends up does not depend on the order containers are built in.  Backwards, so that RemoveAtSwap only ever
	// moves an entry already visited.
	for (int32 Index = Graph.Packages.Num() - 1; Index >= 0; --Index)
	{
		// GetSoftReferences to check if the package is in this container 
		if (Editor.GetSoftReferences(Graph.Packages[Index].CookedPackageId).IsSet())
		{
			InjectPackage(Editor, Graph.Packages[Index]);
			Graph.Packages.RemoveAtSwap(Index);
		}
	}

	InjectClassReferences(Editor);
}

} // namespace UE::Verse::IoStore
