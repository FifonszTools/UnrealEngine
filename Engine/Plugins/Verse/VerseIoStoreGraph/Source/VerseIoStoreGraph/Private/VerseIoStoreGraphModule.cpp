// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"
#include "VerseIoGraph.h"
#include "VerseIoGraphWriter.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseIoStoreGraph, Log, All);

namespace UE::Verse::IoStore
{

class FModule final : public IModuleInterface
{
	virtual void StartupModule() override
	{
#if WITH_EDITOR
		// Created unconditionally; the writer itself is what decides that only a commandlet-driven DLC cook
		// should produce a manifest.
		GraphWriter = MakeUnique<FGraphWriter>();
#endif

		FString ManifestPath;
		if (FParse::Value(FCommandLine::Get(), TEXT("DumpVerseReferenceGraph="), ManifestPath))
		{
			DumpManifest(ManifestPath);
		}
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR
		GraphWriter.Reset();
#endif
	}

	/** Implements -DumpVerseReferenceGraph=<path>, so a graph can be inspected without re-cooking. */
	static void DumpManifest(const FString& ManifestPath)
	{
		FGraph Manifest;
		FString Error;
		if (!FGraph::LoadFromFile(ManifestPath, Manifest, Error))
		{
			UE_LOGF(LogVerseIoStoreGraph, Error, "%ls", *Error);
			return;
		}

		// The E2E assertions parse this output.
		// An unnamed ID is normal for an edge into a separately published module.
		auto NameForDump = [&Manifest](FPackageId Id) -> const UTF8CHAR*
		{
			const FUtf8String& Path = Manifest.DescribeId(Id);
			return Path.IsEmpty() ? UTF8TEXT("<unnamed>") : *Path;
		};

		UE_LOGF(LogVerseIoStoreGraph, Display, "%ls: %d node(s), %d named ID(s)",
			*ManifestPath, Manifest.Nodes.Num(), Manifest.DebugPaths.Num());

		for (const FGraphNode& Node : Manifest.Nodes)
		{
			UE_LOGF(LogVerseIoStoreGraph, Display, "  node 0x%016llX  %s", Node.Id.Value(), NameForDump(Node.Id));
			for (const FName& AssetPackage : Node.AssetPackages)
			{
				UE_LOGF(LogVerseIoStoreGraph, Display, "    -> 0x%016llX  %ls",
					FPackageId::FromName(AssetPackage).Value(), *AssetPackage.ToString());
			}
			for (const FPackageId Dependency : Node.Dependencies)
			{
				UE_LOGF(LogVerseIoStoreGraph, Display, "    -> 0x%016llX  %s", Dependency.Value(), NameForDump(Dependency));
			}
		}
	}

#if WITH_EDITOR
	TUniquePtr<FGraphWriter> GraphWriter;
#endif
};

} // namespace UE::Verse::IoStore

IMPLEMENT_MODULE(UE::Verse::IoStore::FModule, VerseIoStoreGraph);
