// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Features/IModularFeatures.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "Templates/UniquePtr.h"
#include "VerseIoGraph.h"
#include "VerseIoGraphInjector.h"
#include "VerseIoGraphWriter.h"
#include "VerseIoStoreGraphLog.h"

DEFINE_LOG_CATEGORY(LogVerseIoStoreGraph);

namespace UE::Verse::IoStore
{

/**
 * Registers the reference-graph injector as IO Store middleware, one injector per container build, and in the editor
 * creates the writer that produces the graph it injects.
 *
 * It lives in its own plugin rather than in VerseEngine because UnrealPak - which is where containers are actually
 * built - is a Program target with no project, so it only sees plugins its target explicitly enables, and enabling
 * VerseEngine there would drag in Engine and Slate. See UnrealPak.Target.cs.
 */
class FModule final : public IModuleInterface
{
	virtual void StartupModule() override
	{
#if WITH_EDITOR
		// Created unconditionally; the writer itself is what decides that only a commandlet-driven DLC cook
		// should produce a manifest.
		GraphWriter = MakeUnique<FGraphWriter>();
#endif

		IModularFeatures::Get().RegisterModularFeature(IIoStoreMiddlewareFactory::GetModularFeatureName(), &InjectorFactory);

		FString ManifestPath;
		if (FParse::Value(FCommandLine::Get(), TEXT("DumpVerseReferenceGraph="), ManifestPath))
		{
			DumpManifest(ManifestPath);
		}
	}

	virtual void ShutdownModule() override
	{
		IModularFeatures::Get().UnregisterModularFeature(IIoStoreMiddlewareFactory::GetModularFeatureName(), &InjectorFactory);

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

		UE_LOGF(LogVerseIoStoreGraph, Display, "%ls: %d Verse package(s), %d node(s), %d named ID(s)",
			*ManifestPath, Manifest.Packages.Num(), Manifest.NumNodes(), Manifest.DebugPaths.Num());

		for (const FGraphPackage& Package : Manifest.Packages)
		{
			UE_LOGF(LogVerseIoStoreGraph, Display, "  package 0x%016llX", Package.CookedPackageId.Value());
			for (const FGraphNode& Node : Package.Nodes)
			{
				UE_LOGF(LogVerseIoStoreGraph, Display, "    node 0x%016llX  %s", Node.Id.Value(), NameForDump(Node.Id));
				for (const FPackageId AssetPackage : Node.AssetPackages)
				{
					UE_LOGF(LogVerseIoStoreGraph, Display, "      asset 0x%016llX", AssetPackage.Value());
				}
				for (const FPackageId Dependency : Node.Dependencies)
				{
					UE_LOGF(LogVerseIoStoreGraph, Display, "      -> 0x%016llX  %s", Dependency.Value(), NameForDump(Dependency));
				}
			}
		}
	}

#if WITH_EDITOR
	TUniquePtr<FGraphWriter> GraphWriter;
#endif

	TTrivialIoStoreMiddlewareFactory<FGraphInjector> InjectorFactory;
};

} // namespace UE::Verse::IoStore

IMPLEMENT_MODULE(UE::Verse::IoStore::FModule, VerseIoStoreGraph);
