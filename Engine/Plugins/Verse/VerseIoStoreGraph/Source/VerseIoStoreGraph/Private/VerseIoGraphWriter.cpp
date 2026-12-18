// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseIoGraphWriter.h"

#if WITH_EDITOR

#include "Cooker/CookArtifact.h"
#include "CoreGlobals.h"
#include "Interfaces/ITargetPlatform.h"
#include "ISolarisRuntime.h"
#include "IVerseAssetUsageGraph.h"
#include "SolarisLoadCompilerModule.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreMisc.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "UObject/ICookInfo.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"
#include "ULangUEUtils.h"
#include "VerseAssetUsageIndex.h"
#include "VerseClassReferenceCookArtifact.h"
#include "VerseCollapsedReferences.h"
#include "VerseDefinitionPackageId.h"
#include "VerseIoGraph.h"
#include "VerseVM/VVMNames.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseIoGraph, Log, All);

namespace UE::Verse::IoStore
{

using namespace UE::VersePackage;
	
namespace
{

const FName SolarisLoadCompilerModuleName(TEXT("SolarisLoadCompiler"));

/** The Verse package of the compiler's built-in definitions (CSemanticProgram's _BuiltInPackage). It has no UPackage. */
const FName BuiltInVersePackageName(TEXT("$BuiltIn"));

/**
 * The token IDs of the definitions a graph imports from other Verse packages, by the UPackage each one's Verse package
 * compiles to. NAME_None holds those of BuiltInVersePackageName.
 */
using FImportsByUPackage = TMap<FName, TSet<FPackageId>>;

/** The UPackage the given Verse package compiles to, or NAME_None for BuiltInVersePackageName. */
FName GetUPackageOfVersePackage(FName VersePackageName)
{
	if (VersePackageName == BuiltInVersePackageName)
	{
		return NAME_None;
	}
	// An FString because GetUPackagePath expects a null-terminated view.
	const FString VersePackageNameString = VersePackageName.ToString();
	return FName(::Verse::Names::GetUPackagePath(FStringView(VersePackageNameString)).ToView());
}

/** FGraph::AddDefinition for the compiler's (Verse package, scope path) pair. */
FPackageId RegisterDefinition(
	FGraph& Manifest,
	FName VersePackageName,
	const uLang::CUTF8String& DecoratedName)
{
	const FString DecoratedNameString = FULangConversionUtils::ULangStrToFString(DecoratedName);

	TStringBuilder<256> PackageNameString;
	PackageNameString << VersePackageName;

	// Both parts are locals that outlive Path, which is required: FReferenceId holds views.
	const FReferenceId Path(PackageNameString.ToView(), DecoratedNameString);

	FPackageId Id;
	FString Error;
	if (!Manifest.AddDefinition(Path, Id, Error))
	{
		UE_LOGF(LogVerseIoGraph, Fatal, "%ls", *Error);
	}
	return Id;
}

/**
 * Adds an IO node for each of one Verse package's asset-usage nodes that is not IsCullable, with the references that
 * FCollapsedReferences works out for it: its own, plus those of the cullable nodes it calls.  They are grouped under
 * CookedPackageName, the UPackage the VPackage compiles to.
 * 
 * Collects imports from these nodes while crawling, depositing them into InOutImports.
 */
void AddPackageNodes(
	FGraph& IoGraph,
	FImportsByUPackage& InOutImports,
	FName VersePackageName,
	FName CookedPackageName,
	const IAssetUsageGraph& UsageGraph)
{
	using namespace UE::VersePackage;

	FCollapsedReferences CollapsedReferences(UsageGraph);
	const TIndexedBitArray<FAssetUsageNodeIndex>& Kept = CollapsedReferences.GetKeptNodes();

	const int32 NumKept = Kept.CountSetBits();
	if (NumKept == 0)
	{
		// Every definition is package-private and none is reached from one that is kept, so nothing here is reachable
		// from outside the package and the graph accounts for none of its assets.
		return;
	}

	// Nodes/calls and imports both become addressed by ref-only package IDs tokenized from the same pool.
	TIndexedArray<FAssetUsageNodeIndex, FPackageId> NodeIds(UsageGraph.NumNodes());
	TIndexedArray<FAssetUsageImportIndex, FPackageId> ImportIds(UsageGraph.NumImports());
	auto GetNodeRefonlyPackageId = [&IoGraph, VersePackageName, &UsageGraph, &NodeIds](FAssetUsageNodeIndex Node)
	{
		FPackageId& Id = NodeIds[Node];
		if (!Id.IsValid())
		{
			Id = RegisterDefinition(IoGraph, VersePackageName, UsageGraph.GetVersePath(Node));
		}
		return Id;
	};
	auto GetImportRefonlyPackageId = [&IoGraph, &InOutImports, &UsageGraph, &ImportIds](FAssetUsageImportIndex Import)
	{
		FPackageId& Id = ImportIds[Import];
		if (!Id.IsValid())
		{
			const FAssetUsageNodeKey& Key = UsageGraph.GetImport(Import);
			Id = RegisterDefinition(IoGraph, Key.GetPackage(), Key.GetPath());
			// A set: the plugin's other Verse package may import the same definition.
			InOutImports.FindOrAdd(GetUPackageOfVersePackage(Key.GetPackage())).Add(Id);
		}
		return Id;
	};

	FGraphPackage& Package = IoGraph.Packages.AddDefaulted_GetRef();
	Package.CookedPackageId = FPackageId::FromName(CookedPackageName);
	Package.Nodes.Reserve(NumKept);

	TArray<FName> AssetPackages;
	for (const FAssetUsageNodeIndex Node : Kept.GetSetIndices())
	{
		const FUsageReferences& References = CollapsedReferences.GetReferences(Node);

		FGraphNode& Definition = Package.Nodes.AddDefaulted_GetRef();
		Definition.Id = GetNodeRefonlyPackageId(Node);

		// Ascending path indices name lexically ordered paths, so each asset package's paths are consecutive.
		AssetPackages.Reset();
		for (const FSoftObjectPathIndex Asset : References.Assets)
		{
			AddAssetPackageOfSortedPath(AssetPackages, UsageGraph.GetSoftObjectPath(Asset));
		}
		Definition.AssetPackages.Reserve(AssetPackages.Num());
		for (const FName AssetPackage : AssetPackages)
		{
			Definition.AssetPackages.Add(FPackageId::FromName(AssetPackage));
		}

		// Both lists are distinct, and distinct (package, path) pairs are distinct IDs (AddDefinition fails on a
		// collision), so neither needs AddUnique.
		Definition.Dependencies.Reserve(References.Calls.Num() + References.Imports.Num());
		for (const FAssetUsageNodeIndex Callee : References.Calls)
		{
			Definition.Dependencies.Add(GetNodeRefonlyPackageId(Callee));
		}
		for (const FAssetUsageImportIndex Import : References.Imports)
		{
			Definition.Dependencies.Add(GetImportRefonlyPackageId(Import));
		}

		UE_LOGF(LogVerseIoGraph, Verbose,
			"  %ls '%s': class=%s assets=%d edges=%d (imports=%d)",
			*VersePackageName.ToString(), UsageGraph.GetVersePath(Node).AsCString(), UsageGraph.GetParentClass(Node).AsCString(),
			Definition.AssetPackages.Num(), Definition.Dependencies.Num(), References.Imports.Num());
	}
}

/**
 * Builds the graph for the plugin being cooked.
 *
 * Returns false, having logged an error, if the compiler's data cannot vouch for a complete graph - in which case no
 * graph must be stored, because an incomplete one is indistinguishable from a correct one downstream.
 */
bool BuildGraphForPlugin(const FString& DLCPluginName, FGraph& OutManifest, FImportsByUPackage& OutImports)
{
	using namespace ::Verse::Names;
	using namespace UE::VersePackage;

	ISolarisLoadCompilerModule& CompilerModule = ISolarisLoadCompilerModule::Get();

	struct FPluginPackage
	{
		FName VersePackageName;
		/** The cooked package the Verse package compiles to. */
		FName CookedPackageName;
	};
	const FPluginPackage PluginPackages[] = {
		{
			GetVersePackageNameForContent(FName(DLCPluginName)),
			FName(GetUPackagePathForContent(FStringView(DLCPluginName)).ToView()),
		},
		{
			FName(GetVersePackageNameForAssets(FStringView(DLCPluginName)).ToView()),
			FName(GetUPackagePathForAssets(FStringView(DLCPluginName)).ToView()),
		},
	};

	FGraph Manifest;
	FImportsByUPackage Imports;

	/** Only for the log line: the asset-usage nodes of every package, kept or not. */
	int32 NumUsageNodes = 0;

	// What became of each package, so that an empty graph can be diagnosed from a shipped cook log.
	TStringBuilder<256> PackageOutcomes;
	auto RecordOutcome = [&PackageOutcomes](FName VersePackageName, const TCHAR* Outcome)
	{
		PackageOutcomes << (PackageOutcomes.Len() > 0 ? TEXT("; ") : TEXT("")) << TEXT('\'') << VersePackageName << TEXT("' ") << Outcome;
	};

	for (const FPluginPackage& PluginPackage : PluginPackages)
	{
		const FName VersePackageName = PluginPackage.VersePackageName;

		// Shared, not copied: this compile's graph stays valid for as long as this holds it.
		const TSharedPtr<const IAssetUsageGraph> AssetUsage = CompilerModule.GetAssetUsage(VersePackageName);
		if (!AssetUsage)
		{
			// Not compiled or loaded: a plugin with no Verse source has no Content package, and one without asset
			// reflection no Assets package.
			RecordOutcome(VersePackageName, TEXT("not registered"));
			continue;
		}
		if (AssetUsage->NumNodes() == 0)
		{
			// The caller has established that the asset-usage pass ran, so this is a package with no pathable
			// definitions (only using-declarations, say), not missing data.
			RecordOutcome(VersePackageName, TEXT("has an empty asset graph"));
			continue;
		}

		checkf(CompilerModule.GetWorkingRuntime()->IsCompiled(VersePackageName) == ::Verse::EVersePackageCompiled::Compiled,
			TEXT("Verse package '%s' of the plugin being cooked was not compiled from source."),
			*VersePackageName.ToString());

		RecordOutcome(VersePackageName, TEXT("has asset-graph definitions"));
		// Names the cooked package next to its ID, which is all the container build has to log it by.
		UE_LOGF(LogVerseIoGraph, Display, "Verse package '%ls' (cooked as '%ls', 0x%016llX): asset graph has %d definition(s)",
			*VersePackageName.ToString(), *PluginPackage.CookedPackageName.ToString(),
			FPackageId::FromName(PluginPackage.CookedPackageName).Value(), AssetUsage->NumNodes());

		NumUsageNodes += AssetUsage->NumNodes();
		AddPackageNodes(Manifest, Imports, VersePackageName, PluginPackage.CookedPackageName, *AssetUsage);
	}

	// No sorting here: FGraph::Save writes in a canonical order whatever order the compiler handed things over in.

	// Every kept asset-usage node became exactly one IO node.
	UE_LOGF(LogVerseIoGraph, Log,
		"Collapsed %d of %d definition(s) out of the Verse reference graph for plugin '%ls' (the package-private ones "
		"with at most %d asset package(s) + import(s)), leaving %d edge(s).",
		NumUsageNodes - Manifest.NumNodes(), NumUsageNodes, *DLCPluginName, MaxInlinedReferences, Manifest.NumEdges());

	if (Manifest.IsEmpty())
	{
		// Still store it. An absent graph and an empty one mean different things to the container build, and only the
		// empty one says "this cook ran and found nothing" rather than "nobody told me".
		//
		// The outcomes say why, so an empty graph can be diagnosed from a shipped cook log instead of a debugger:
		// "not registered" means the plugin has no such package (or its name disagrees with the plugin's), whereas an
		// empty asset graph with the pass enabled means the compiler recorded no per-definition dependencies and the
		// fault is upstream in FAssetUsageVisitor.
		UE_LOGF(LogVerseIoGraph, Display,
			"No Verse reference graph edges for plugin '%ls' (%ls); storing an empty graph.",
			*DLCPluginName, *PackageOutcomes);
	}

	OutManifest = MoveTemp(Manifest);
	OutImports = MoveTemp(Imports);
	return true;
}

/**
 * Removes Graph's edges to imported definitions that the installed game already has: $BuiltIn's, which have no
 * UPackage, and those whose UPackage the base game cooked for TargetPlatform. No container of the DLC holds a node
 * for them, so an On Demand install could not resolve those edges. Every other import keeps its edges, including those
 * whose UPackage the cook cannot classify because it has no base-game AssetRegistry for TargetPlatform.
 */
void RemoveBaseGameImports(
	FGraph& Graph,
	const FImportsByUPackage& Imports,
	const ICookInfo& CookInfo,
	const ITargetPlatform* TargetPlatform)
{
	bool bReportedNoBaseGameRegistry = false;
	TSet<FPackageId> BaseGameImports;
	for (const TPair<FName, TSet<FPackageId>>& Pair : Imports)
	{
		const FName UPackageName = Pair.Key;
		const TOptional<bool> bCookedInBaseGame =
			UPackageName.IsNone() ? TOptional<bool>(true) : CookInfo.IsCookedInBaseGame(UPackageName, TargetPlatform);
		if (!bCookedInBaseGame.IsSet() && !bReportedNoBaseGameRegistry)
		{
			bReportedNoBaseGameRegistry = true;
			UE_LOGF(LogVerseIoGraph, Error,
				"The cook has no usable base-game AssetRegistry for platform %ls, so imports of base-game Verse "
				"definitions cannot be culled.  On Demand install will try and fail to resolve these.  See LogCook for "
				"why the AssetRegistry is missing.",
				*TargetPlatform->PlatformName());
		}
		if (bCookedInBaseGame.Get(false))
		{
			UE_LOGF(LogVerseIoGraph, Verbose, "Omitting imports of %d definition(s) of base-game package '%ls'.",
				Pair.Value.Num(), UPackageName.IsNone() ? *BuiltInVersePackageName.ToString() : *UPackageName.ToString());
			BaseGameImports.Append(Pair.Value);
		}
		else
		{
			// The On Demand install must find these in some container, so a missing one is an install failure; this
			// names the packages to look for.
			UE_LOGF(LogVerseIoGraph, Log,
				"Keeping imports of %d definition(s) of package '%ls', which the base-game AssetRegistry does not record "
				"as cooked.", Pair.Value.Num(), *UPackageName.ToString());
		}
	}
	if (BaseGameImports.IsEmpty())
	{
		return;
	}

	int32 NumRemovedEdges = 0;
	for (FGraphPackage& Package : Graph.Packages)
	{
		for (FGraphNode& Node : Package.Nodes)
		{
			// Order does not matter: FGraph::Save sorts.
			NumRemovedEdges += Node.Dependencies.RemoveAllSwap(
				[&BaseGameImports](FPackageId Id) { return BaseGameImports.Contains(Id); });
		}
	}

	// Their names no longer describe anything in the graph. No node has such an ID: a node is a definition of the
	// plugin's own Verse packages, which the base game did not cook.
	for (const FPackageId Id : BaseGameImports)
	{
		Graph.DebugPaths.Remove(Id);
	}

	UE_LOGF(LogVerseIoGraph, Log,
		"Removed %d edge(s) to %d imported definition(s) that the base game provides from the Verse reference graph.",
		NumRemovedEdges, BaseGameImports.Num());
}

} // namespace

/**
 * Contributes the graph to the cook's oplog at the end of the cook. For a Zen cook that stores it in Zen server with
 * the cooked packages, which is where the container build reads cook output from.
 */
class FGraphCookArtifact final : public UE::Cook::ICookArtifact
{
public:
	struct FPending
	{
		/** The DLC whose Verse build produced the graph, checked against the DLC actually being cooked. */
		FString DLCName;
		/** Still has every import's edges; which ones the base game provides can differ between platforms. */
		FGraph Graph;
		FImportsByUPackage Imports;
	};

	/**
	 * The graph from the last Verse build of the DLC being cooked, or unset if that build could not produce a complete
	 * one (FGraphWriter::OnBuildComplete has logged why).
	 *
	 * Overwritten rather than accumulated: the prewarmed content-worker engine builds Verse once for its
	 * __PREWARM_PLACEHOLDER__ before the real cook command arrives, so the last build to complete is the one that
	 * describes what is actually cooked. Kept after it is stored, because StoreDataInOplog runs once per platform.
	 */
	TOptional<FPending> Pending;

	/** The cook session this artifact is registered with. Set by FGraphWriter::OnConfigureCookSession. */
	UE::Cook::ICookInfo* CookInfo = nullptr;

	virtual FString GetArtifactName() const override
	{
		return TEXT("VerseReferenceGraph");
	}

	virtual void StoreDataInOplog(UE::Cook::Artifact::FStoreDataInOplogContext& Context) override
	{
		if (CookInfo == nullptr)
		{
			return;
		}

		const FString DLCName = CookInfo->GetDLCName();

		// IPackageWriter::AppendOp is a no-op unless the writer stores an oplog (Zen). A loose cook would drop the graph
		// without a word, and the container build would then see no Verse edges for this plugin at all. Without an
		// oplog there is no earlier graph to hide either, so a cook with nothing to store has nothing to report.
		if (!CookInfo->GetCookCapabilities(Context.TargetPlatform).bOplogAttachments)
		{
			if (Pending.IsSet())
			{
				UE_LOGF(LogVerseIoGraph, Error,
					"The cook for plugin '%ls' does not write an oplog (it is not a Zen cook), so its Verse reference "
					"graph cannot be stored and the container build would see no Verse edges for it.",
					*DLCName);
			}
			return;
		}

		const FName Key = FGraph::GetOplogKey(DLCName);

		// Every other path stores something under Key: an incremental cook keeps the previous cook's ops, so storing
		// nothing would leave its graph looking as though it described this cook.
		FCbWriter Writer;
		if (!Pending.IsSet())
		{
			UE_LOGF(LogVerseIoGraph, Display,
				"No Verse reference graph was built for plugin '%ls'; storing a tombstone in the oplog as '%ls'.",
				*DLCName, *Key.ToString());
			FGraph::SaveAbsent(Writer, TEXT("the cook built no graph; see its log for why"));
			Context.AppendOp(Key, Writer.Save().AsObject());
			return;
		}

		if (!Pending->DLCName.Equals(DLCName, ESearchCase::IgnoreCase))
		{
			UE_LOGF(LogVerseIoGraph, Error,
				"The Verse reference graph was built for plugin '%ls' but the cook is for plugin '%ls'; storing a "
				"tombstone in the oplog rather than the wrong plugin's graph.",
				*Pending->DLCName, *DLCName);
			FGraph::SaveAbsent(Writer, TEXT("the cook built a graph for a different plugin"));
			Context.AppendOp(Key, Writer.Save().AsObject());
			return;
		}

		// The base-game AssetRegistry is per platform, and this runs once per platform.
		FGraph Graph = Pending->Graph;
		RemoveBaseGameImports(Graph, Pending->Imports, *CookInfo, Context.TargetPlatform);

		Graph.Save(Writer);
		Context.AppendOp(Key, Writer.Save().AsObject());

		UE_LOGF(LogVerseIoGraph, Display,
			"Stored Verse reference graph for plugin '%ls' in the oplog as '%ls' (%d node(s), %d edge(s), %d named ID(s)).",
			*DLCName, *Key.ToString(), Graph.NumNodes(), Graph.NumEdges(), Graph.DebugPaths.Num());
	}
};

FGraphWriter::FGraphWriter()
	: Artifact(MakeRefCount<FGraphCookArtifact>())
{
	OnConfigureCookSessionHandle =
		UE::Cook::FDelegates::ConfigureCookSession.AddRaw(this, &FGraphWriter::OnConfigureCookSession);

	if (ISolarisLoadCompilerModule::IsLoaded())
	{
		BindToCompiler();
		return;
	}

	// This module loads at PostConfigInit, before SolarisLoadCompiler (PreLoadingScreen), so the compiler usually is
	// not there yet. Binding the moment it loads, rather than at some later engine-init delegate, guarantees no Verse
	// build can complete unobserved.
	OnModulesChangedHandle = FModuleManager::Get().OnModulesChanged().AddRaw(this, &FGraphWriter::OnModulesChanged);
}

FGraphWriter::~FGraphWriter()
{
	if (OnModulesChangedHandle.IsValid())
	{
		FModuleManager::Get().OnModulesChanged().Remove(OnModulesChangedHandle);
	}

	if (OnBuildCompleteHandle.IsValid() && ISolarisLoadCompilerModule::IsLoaded())
	{
		ISolarisLoadCompilerModule::Get().OnBuildComplete().Remove(OnBuildCompleteHandle);
	}

	if (OnConfigureCookSessionHandle.IsValid())
	{
		UE::Cook::FDelegates::ConfigureCookSession.Remove(OnConfigureCookSessionHandle);
	}

	// The cooker may still hold a reference to the artifact; make sure it no longer points at a session through us.
	Artifact->CookInfo = nullptr;
}

/**
 * The point in the pipeline where the un-flattened per-definition graph exists. Building it here and storing it at
 * the end of the cook is not a convenience - see the class comment for why the two cannot be the same moment.
 */
void FGraphWriter::BindToCompiler()
{
	OnBuildCompleteHandle = ISolarisLoadCompilerModule::Get().OnBuildComplete().AddRaw(this, &FGraphWriter::OnBuildComplete);
}

void FGraphWriter::OnModulesChanged(FName ModuleName, EModuleChangeReason Reason)
{
	if (Reason == EModuleChangeReason::ModuleLoaded && ModuleName == SolarisLoadCompilerModuleName)
	{
		FModuleManager::Get().OnModulesChanged().Remove(OnModulesChangedHandle);
		OnModulesChangedHandle.Reset();
		BindToCompiler();
	}
}

void FGraphWriter::OnBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults)
{
	if (!BuildResults->bSuccess)
	{
		return;
	}

	// Same gate as the DLC asset-preloading branch in FSolarisEditorModule::OnScriptBuildComplete: this only makes
	// sense during the commandlet-driven cook of a specific plugin.  The cook session is not configured yet at this
	// point, so the command line is the only place to learn which plugin that is.
	FString DLCPluginName;
	if (!FParse::Value(FCommandLine::Get(), TEXT("DLCNAME="), DLCPluginName) || !IsRunningCommandlet())
	{
		return;
	}

	// Whatever an earlier build staged no longer describes what is being cooked. If this build cannot produce a
	// complete graph, none must be stored: the tombstone StoreDataInOplog writes instead says "nobody told me", while
	// a stale or partial graph silently claims edges are complete.
	Artifact->Pending.Reset();

	if (!BuildResults->bAssetUsageGraphed)
	{
		UE_LOGF(LogVerseIoGraph, Log,
			"The Verse build did not graph asset usage, not writing an IO graph for plugin '%ls'.", *DLCPluginName);
		return;
	}

	FGraphCookArtifact::FPending NewPending;
	NewPending.DLCName = DLCPluginName;
	if (BuildGraphForPlugin(DLCPluginName, NewPending.Graph, NewPending.Imports))
	{
		Artifact->Pending.Emplace(MoveTemp(NewPending));
	}
}

void FGraphWriter::OnConfigureCookSession(UE::Cook::ICookInfo& CookInfo)
{
	using namespace UE::Cook;

	// Before the gate, so that a later session that is not a DLC cook does not keep an earlier DLC's artifact.
	if (ClassReferenceArtifact)
	{
		CookInfo.UnregisterArtifact(ClassReferenceArtifact.GetReference());
		ClassReferenceArtifact.SafeRelease();
	}

	// Only a by-the-book DLC cook produces a plugin's containers, which is what the graph is for. Registering the same
	// artifact again in a later session is a no-op on the cooker's side, so no unregistration is needed in between.
	if (CookInfo.GetCookType() != ECookType::ByTheBook || CookInfo.GetCookingDLC() != ECookingDLC::Yes)
	{
		return;
	}

	Artifact->CookInfo = &CookInfo;
	CookInfo.RegisterArtifact(Artifact.GetReference());

	ClassReferenceArtifact = new FVerseClassReferenceCookArtifact(CookInfo);
	CookInfo.RegisterArtifact(ClassReferenceArtifact.GetReference());
}

} // namespace UE::Verse::IoStore

#endif // WITH_EDITOR
