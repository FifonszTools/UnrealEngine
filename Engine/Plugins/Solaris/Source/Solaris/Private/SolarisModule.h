// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ISolarisModule.h"

#include "AutoRTFM/Defines.h"
#include "Misc/Optional.h"
#include "SolarisStringKey.h"
#include "Tasks/Pipe.h"
#include "Templates/SharedPointer.h"
#include "UObject/ICookInfo.h"
#include "UObject/StrongObjectPtr.h"
#include "VerseVM/VVMPackageTypes.h"
#include "VerseVM/VVMPersistence.h"
#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Misc/Optional.h"
#include "uLang/Common/Text/UTF8String.h"
#include "VerseScope.h"
#include "VerseContentScope.h"
#include "AssetRegistry/AssetData.h"

#if WITH_VERSE_COMPILER
#include "Containers/Set.h"
#include "SolFileSystemBroker.h"
#include "uLang/Toolchain/ModularFeatureManager.h"
#include "uLang/Parser/ParserPass.h"
#include "uLang/SemanticAnalyzer/IRGeneratorPass.h"
#include "uLang/SemanticAnalyzer/SemanticAnalyzerPass.h"

#if WITH_VERSE_BPVM
#include "SolarisBpVmAssembler.h"
#else
#include "VVMAssembler.h"
#endif
#endif // WITH_VERSE_COMPILER

class FSolarisRuntime;
class SDockTab;
class USolarisGameFeatureObserver;
class USolarisVniGameFeatureObserver;
enum class EVersePackageType : uint8;
struct ISolarisIdeDiagnostics;

#if WITH_VERSE_COMPILER
namespace uLang
{
	class CSourcePackage;
	class CSourceProject;
	enum class EVerseScope : uint8_t;
	enum class EPackageRole : uint8_t;
}

namespace Verse::Assets
{
	class FKnownAssetTypes;
}

/* FSolarisUEToolchain
 *****************************************************************************/

/** Instantiates the passes we want for our uLang compiler toolchain. */
struct AUTORTFM_DISABLE FSolarisUEToolchain
{
	explicit FSolarisUEToolchain(TSharedPtr<FSolarisRuntime> InRuntime);

	uLang::TModularFeatureRegHandle<uLang::CParserPass>                    Parser;
	uLang::TModularFeatureRegHandle<uLang::CSemanticAnalyzerPass>          SemanticAnalyzer;
	uLang::TModularFeatureRegHandle<uLang::CIrGeneratorPass>               IrGenerator;
#if WITH_VERSE_BPVM
	uLang::TModularFeatureRegHandle<FSolarisBlueprintAssembler>            Assembler;
#else
	uLang::TModularFeatureRegHandle<FVerseVmAssembler>                     Assembler;
#endif
};
#endif // WITH_VERSE_COMPILER

// Settings of a package
// This mirrors CSourcePackage::SSettings in the compiler
struct FVersePackageSettings
{
	uLang::CUTF8String                   _VersePath;            // Verse path of the root module of this package
	EVerseScope::Type                    _VerseScope = EVerseScope::PublicUser; // Origin/visibility of Verse code in this package
	EVersePackageRole                    _VersePackageRole = EVersePackageRole::Source;
	uLang::TOptional<uint32>             _VerseVersion;         // The language version the package targets.
	uLang::TOptional<uint32>             _UploadedAtFNVersion;  // Only set for constraint `_VersePackageRole`.
	bool                                 _bTreatModulesAsImplicit = false;
	uLang::TArray<uLang::CUTF8String>    _DependencyPackages;   // Names of packages this package is dependent on
	uLang::TOptional<uLang::CUTF8String> _VniDestDir;           // Destination directory for VNI generated C++ code (fully qualified)
	bool                                 _bAllowExperimental = false; // If true, this package can use experimental definitions (but cannot publish in UEFN).
	bool                                 _bEnableSceneGraph = false; // If true, this package can use scene graph (which impacts the generated asset digest)
	bool                                 _bEnableSceneGraphAnimation = false; // If true, this package can use scene graph animation (which impacts the generated asset digest)
	bool                                 _bEnableSkeletalMeshAsComponent = false; // If true, skeletal meshes reflect as a plain mesh_component when scene graph animation is off (impacts the generated asset digest)
	// Whether to include asset redirectors in asset reflection.
	bool                                 _bEnableAssetRedirectorReflection = false;
	// Default accessibility for modules created (solely) by asset reflection.
	EVerseAssetAccessSpecifier::Type     _DefaultAssetAccessSpecifier = EVerseAssetAccessSpecifier::Private;
	// Extra Verse paths granted access by the default scoped{} of asset-reflected modules.
	uLang::TArray<uLang::CUTF8String>    _AdditionalScopedAccessPaths;
	// If false, asset manifest packages derived from this package should not
	// generate classes without any contained definitions.  Only referenced
	// when _VersePackageRole is Source.
	bool                                 _bDefsInClassesInAssetManifests = true;
	bool                                 _bEnableVNI = true; // If true, non-imported native types will require VNI generated code.  Otherwise UHT generated code will be used
	uLang::TArray<uLang::CUTF8String>    _VerseRootModuleScopes; // If non-empty, specifies the Verse paths that the root module is scoped to.
};

// Specification of a package embedded in a project file
// This mirrors SPackageDesc in the compiler
struct FVersePackageDesc
{
	uLang::CUTF8String _Name;
	uLang::CUTF8String _PublicName;
	uLang::CUTF8String _DirPath; // Main directory where source files for this package are found, empty if none
	FVersePackageSettings _Settings;
	EVersePackageType _PackageType; // Redundant (can be deduced from _Name) but stored here for efficiency
	bool _bEnableVerseAssetReflection;
};

class FVerseVMEngineEnvironment;

/* FSolarisModule
 *****************************************************************************/

class FSolarisModule : public ISolarisModule
{
public:
	AUTORTFM_DISABLE FSolarisModule() = default;
	AUTORTFM_DISABLE ~FSolarisModule() = default;
	
	static FSolarisModule& Get()
	{
		return FModuleManager::LoadModuleChecked<FSolarisModule>("Solaris");
	}

#if WITH_VERSE_COMPILER
	/**
	 * Get/create file system handle for Verse file operations
	 */
	AUTORTFM_DISABLE const uLang::TSRef<FSolFileSystemBroker>& GetVerseFileHandler() const;

	/**
	 * Look up the digest for a given package in the compiled package registry.
	 */
	AUTORTFM_DISABLE void FindDigestsForPackage(uLang::CSourcePackage& Package) const;

	/**
	* Sets the fingerprints for a successfully compiled project's packages in the compiled package registry. These
	* fingerprints are stored so they may be compared against the next time we compile.
	*/
	AUTORTFM_DISABLE void SetLastBuildFingerprintsForProject(const uLang::TSRef<uLang::CSourceProject>& SourceProject, const uLang::SBuildParams& BuildParams);
#endif // WITH_VERSE_COMPILER

	/** The concrete runtime, for code inside the Solaris module that needs more than ISolarisRuntime offers. */
	TSharedRef<FSolarisRuntime> GetSolarisRuntime() const
	{
		return SolRuntime.ToSharedRef();
	}

private:
	//~ Begin IModuleInterface API
	AUTORTFM_DISABLE virtual void StartupModule() override;
	AUTORTFM_DISABLE virtual void ShutdownModule() override;
	//~ End IModuleInterface API

	//~ Begin ISolarisModule interface
	virtual TSharedRef<ISolarisRuntime> GetRuntime() const override;

	virtual TSharedRef<ISolarisLeaderboards> GetLeaderboards() const override;

	virtual TSharedRef<Verse::IVersePersistence> GetPersistence() const override;

#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE virtual TSharedRef<ISolarisIde> MakeDevEnvironment(const FSolIdeConfig& Config) const override;
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateProjectSource(
		const TCHAR* ProjectName,
		EBuildMode BuildMode,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics,
		const FVerseProjectContainer* PackagesToOverwriteForHotReload = nullptr) const override;
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateVniProjectSource(
		const TCHAR* ProjectName,
		TArrayView<const FVniPackageDesc*> RootPackages,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) const override;
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> GetProjectSource(
		const FString& ProjectFilePath,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) const override;
	AUTORTFM_DISABLE virtual int IncrementalizeProjectSource(const TSharedRef<ISolIdeSourceProject>& SourceProject, const uLang::SBuildParams& BuildParams, EBuildMode BuildMode, FIncrementalizeOutcome* OutOutcome, ISolarisIdeDiagnostics* CachedDiagnosticsSink, bool bReplayCachedStatistics) const override;
	virtual void ResetIncrementalState() override;
	AUTORTFM_DISABLE virtual void CombineUserSnapshotWithCookedPackages(const TSharedRef<ISolIdeSourceProject>& SourceProject, const TSharedRef<ISolIdeSourceProject>& SnapshotProject) override;
	AUTORTFM_DISABLE virtual TOptional<TSharedRef<ISolIdeSourceProject>> CreateSnapshot(const TSharedRef<ISolIdeSourceProject> SourceProject, const FString& SnapshotBasePath) override;
	AUTORTFM_DISABLE virtual bool IsSnapshotValid(const FString& SnapshotBasePath) const override;
	AUTORTFM_DISABLE virtual void CacheKnownAssetTypes() override;
	virtual TSharedRef<IVplHost> MakeVplFromDataSource(const TSharedRef<ISolIdeDataSource>& InDataSource) const override;
	virtual TSharedRef<IVersaTilesIde> MakeVplIde(const uLang::CUTF8String& ProjectFilePath, const uLang::CUTF8String& Document, const uLang::EVersaTilesIdeLayout InDisplayType, const TSharedRef<SDockTab>& ConstructUnderMajorTab, const FVisualVerseBuildDelegates& Config, const TSharedPtr<SWindow> ConstructUnderWindow = nullptr) const override;
	virtual TSharedRef<SWidget> Dev_MakeVstTreeFromDataSource(const TSharedRef<ISolIdeDataSource>& InDataSource) const override;
	virtual void GetVersePackages(FVerseProjectContainer& OutPackages, const TFunctionRef<bool(FVersePackageContainer&)>& Filter, const FVerseProjectContainer& InPackagesToRecompile) override;
	virtual void RegisterOnRequestVniJitDelegate(FOnRequestVniJit Delegate) override;
	virtual void UnregisterOnRequestVniJitDelegate() override;
	virtual FOnRequestVerseBuildDelegate& OnRequestVerseBuild() override;
#endif // WITH_VERSE_COMPILER

	DECLARE_DERIVED_EVENT(FSolarisModule, ISolarisModule::FOnVersePluginMountedEvent, FOnVersePluginMountedEvent);
	virtual FOnVersePluginMountedEvent& OnVersePluginMounted() override;

	DECLARE_DERIVED_EVENT(FSolarisModule, ISolarisModule::FOnVersePluginDismountedEvent, FOnVersePluginDismountedEvent);
	virtual FOnVersePluginDismountedEvent& OnVersePluginDismounted() override;

	DECLARE_DERIVED_EVENT(FSolarisModule, ISolarisModule::FOnEntitlementsLinkedEvent, FOnEntitlementsLinkedEvent);
	virtual FOnEntitlementsLinkedEvent& OnEntitlementsLinked() override;

#if WITH_VERSE_BPVM
	bool GetDebugCallstack(Verse::FAddDiagnosticEntry&& AddDiagnosticEntry, Verse::ECallstackOptions Options, const FFrame* StackFrame) const;
#endif

	/// This is responsible for routing Verse runtime error diagnostics to Crash Reporter.
	/// This should be the main way Verse runtime errors in UEFN get logged in the engine and reported to Crash Reporter; other
	/// subscribers of `OnVerseRuntimeError` should refrain from attempting to format a different callstack or attempting to send
	/// duplicate reports and just call `Verse::FormatCallstack` instead.
	virtual bool ReportVerseRuntimeErrorToCrashReporter(
		const Verse::ERuntimeDiagnostic Diagnostic,
		const FText& Message,
		const TArray<TPair<FString, FString>>& AdditionalRuntimeProperties,
		const TArray<TPair<FString, FString>>& AdditionalRuntimeSections,
		const TArray<TPair<FString, FString>>& AdditionalGameDataProperties,
		const TArray<TPair<FString, FString>>& AdditionalGameDataSections,
		const FString& RuntimeErrorText) override;

	AUTORTFM_DISABLE virtual void AllowDebugging(bool bAllow) override;
	virtual bool IsDebuggingAllowed() const override;
	virtual void AddPluginToDenyList(const FString& PluginName) override;
	virtual void RemovePluginFromDenyList(const FString& PluginName) override;
	virtual void SetIsDuplicatingPlugin(const bool bIsDuplicatingPlugin) override;
	virtual bool IsDuplicatingPlugin() const override;
	virtual void InvalidateCachedAllVersePackages() const override;
	virtual bool IsValidVerseDirectory(const FString& DirectoryPath) const override;
	virtual FOnIsExperimentalAllowed& OnIsExperimentalAllowed() override;
	virtual void ResetPersistence() override;
	virtual bool HaveAllModuleLoadingPhasesCompleted() const override { return bAllModuleLoadingPhasesComplete; }
	virtual bool HasStaleContentBindings() const override;
	virtual bool IsVerseBuildCurrentlyDeferred() const override;
	virtual void SetShouldScheduleBuild(const bool bInShouldScheduleBuild) override;
	virtual void TryHandlingDeferredPlugins(const TSharedPtr<IPlugin>& MaybePlugin = nullptr, TFunction<void(const TSharedRef<FSolBuildResults>&)> CallbackToExecuteAfterBuild = {}) override;
	virtual FOnRequestPluginOverriddenDependencies& OnRequestPluginOverriddenDependencies() override;
	virtual void UpdatePluginOverriddenDependencies(const TSharedRef<IPlugin>& Plugin) override;
	virtual FString GetPluginPublishedVerseFilesDir(const TSharedRef<IPlugin>& Plugin) const override;
	virtual FOnGetPluginPublishedVerseFilesDir& OnGetPluginPublishedVerseFilesDir() override;
	virtual const FString& GetCurrentSessionId() override;
	//~ End ISolarisModule interface

	friend USolarisGameFeatureObserver;

	bool IsExperimentalAllowed(bool bIsExperimentalPluginVersion, EVerseScope::Type PluginVerseScope) const;

	/**
	   Allows for adding a new deferred operation to be run when the Asset Registry finishes all its current asynchronous scans.
	   For more information, refer to the comment in `FSolarisModule::ExecuteDeferredPluginsToHandle`.
	 */
	void DeferPluginToHandleWhenGatheringCompletes(const TSharedRef<IPlugin>& MaybePlugin);

	/**
	 * Convert a VNI package to a FVersePackageDesc
	 */
	FVersePackageDesc ConvertVniPackage(const FVniPackageDesc* VniPackage) const;

#if WITH_VERSE_COMPILER
	/**
	 * Create project from list of packages
	 */
	AUTORTFM_DISABLE TOptional<TSharedRef<ISolIdeSourceProject>> CreateProjectSource(
		const TCHAR* ProjectName,
		const TArray<FVersePackageDesc>& InPackages,
		EBuildMode BuildMode,
		const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics,
		const FVerseProjectContainer* PackagesToOverwriteForHotReload = nullptr) const;

	/**
	 * Determine if a package should be external
	 */
	bool IsPackageExternal(FName VersePackageName, EBuildMode BuildMode) const;
#endif // WITH_VERSE_COMPILER

	AUTORTFM_DISABLE void JitVniPackages(TArrayView<const FVniPackageDesc*> PackageDescs, IVerseNativeModule::EVniJitTask Task);
	AUTORTFM_DISABLE void PurgeVniPackage(const FVniPackageDesc* VniPackage);

	// TSharedPtr, so that the passes are not instantiated until Startup()
	TSharedPtr<FSolarisRuntime> SolRuntime;

	TSharedPtr<ISolarisLeaderboards> Leaderboards;

	TSharedPtr<Verse::IVersePersistence> Persistence;

	TSharedPtr<FVerseVMEngineEnvironment> VerseVMEngineEnvironment;

	/// This is for allowing the `ValkyrieEditor`'s `DuplicatePluginCommandlet` to notify Solaris that a plugin
	/// duplication is in process. In order to avoid needlessly re-generating a VS code workspace/`.vproject` with the
	/// wrong package inserted into it (since part of the duplication process creates a copy of the project in a
	/// temporary location with a UUID).
	bool bIsDuplicatingPlugin = false;

#if WITH_VERSE_COMPILER
	TOptional<FSolarisUEToolchain> ToolchainPasses;

	mutable uLang::TSPtr<FSolFileSystemBroker> VerseFileHandler;
#endif // WITH_VERSE_COMPILER

	// Set of plugins which should be ignored when creating verse project source
	TSet<FString> PluginDenyList;

	FDelegateHandle PostGarbageCollectDelegateHandle;

	struct FVersePackages
	{
		const TArray<FVersePackageDesc> Packages;
		const TMap<FName, FVersePackageDesc*> Lookup;
	};

	TSharedRef<FVersePackages> GetAllVersePackages(const FVerseProjectContainer& InPackagesToRecompile = {}) const;

	struct FVersePluginContentInfo
	{
		FVersePluginContentInfo(TSharedRef<IPlugin> InPlugin, FString InPublishedContentDirectory, FString InPublishedAssetsDirectory, bool bInHasCookedVerseContent)
		: Plugin(::MoveTemp(InPlugin))
			, PublishedContentDirectory(::MoveTemp(InPublishedContentDirectory))
			, PublishedAssetsDirectory(::MoveTemp(InPublishedAssetsDirectory))
			, bHasCookedVerseContent(bInHasCookedVerseContent)
		{
		}

		TSharedRef<IPlugin> Plugin;

		/*
		 * This caches any additional overridden plugin dependencies that the Verse compiler needs to consider when
		 * constructing the source project for compilation. Note that these are _additive_; they do not replace the
		 * existing dependencies that may already be specified in the existing plugin's descriptor.
		 */
		TSet<TSharedRef<IPlugin>> AdditionalOverriddenDependencies;
		FString PublishedContentDirectory;
		FString PublishedAssetsDirectory;
		bool bHasCookedVerseContent = false;
	};

private:
	FVersePluginContentInfo* FindOrAddMountedPlugin(const TSharedRef<IPlugin>& Plugin);
	bool FindCookedVerseContent(const TSharedRef<IPlugin>& Plugin);
	/// Loads a mount point's cooked Verse packages, if it has any, into the compiled package registry. True if it has.
	bool FindCookedVerseContent(FStringView MountPointName);
	void RemoveMountedPlugin(const TSharedRef<IPlugin>& Plugin);
	// Sets the Verse/TotalContentPackageMB and Verse/TotalAssetsPackageMB CSV stats to the summed uncompressed size of every mounted
	// module's `_Verse` and `_Verse/Assets` packages, and logs ChangedPlugins' packages with the per-category and combined totals.
	void UpdateTotalPackageSizeCsvStats(TConstArrayView<TSharedRef<IPlugin>> ChangedPlugins, bool bMounted) const;
	void OnNewPluginMounted(IPlugin& Plugin);
	void OnPluginUnmounted(IPlugin& Plugin);
	void OnPostEngineInit();
	void OnGameFeaturePolicyPreInit();
	void OnEnginePreExit();
	AUTORTFM_DISABLE void OnAllModuleLoadingPhasesComplete();
	AUTORTFM_DISABLE void OnGameSessionIDChanged(const FString& SessionId);

#if WITH_EDITOR
		void ModifyCook(UE::Cook::ICookInfo&, TArray<UE::Cook::FPackageCookRule>&);
#endif

	FVersePluginContentInfo* FindMountedPlugin(const TSharedRef<IPlugin>& Plugin);

	/// This will immediately ask for an incremental Verse build to be performed.
	TSharedPtr<FSolBuildResults> RequestVerseBuild();

	/// This contains a queue of plugins to handle operations for after the asset registry is done gathering the data for them.
	/// For more information, refer to the comment in `HandleDeferredPlugins`.
	TArray<TSharedRef<IPlugin>> DeferredPluginsToHandle;

	/// Related to the above, this contains the queued callbacks that are scheduled to be executed post-handling of all the deferred plugins above.
	TArray<TFunction<void(const TSharedRef<FSolBuildResults>&)>> DeferredPostBuildCallbacksToExecute;

	/**
	 * Gather Verse packages currently known to the engine
	 */
	TArray<FVersePackageDesc> GatherAllVersePackages(const FVerseProjectContainer& InPackagesToRecompile) const;
	TArray<FVersePackageDesc> GatherAllVniPackages() const;

	// bShouldAssetRegistryScanPaths is true iff IAssetRegistry::ScanPathsSynchronous() should be
	// called to check for Verse snippets in uncooked packages.
	// The server uses only cooked packages, so it should never need to scan for snippets.
	// TODO: Remove this #if. It is only needed to support uncooked framework in cooked images.
#if WITH_VERSE_BPVM
	static constexpr bool bShouldAssetRegistryScanPaths = WITH_EDITOR || WITH_EDITORONLY_DATA;
#else
	static constexpr bool bShouldAssetRegistryScanPaths = true;
#endif

#if WITH_VERSE_COMPILER
	TArray<FVersePackageDesc> GatherAllVniPackages(TArrayView<const FVniPackageDesc*> RootPackages) const;

	TUniquePtr<Verse::Assets::FKnownAssetTypes> KnownAssetTypes; // Cached database of known asset types

	AUTORTFM_DISABLE virtual void RegisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) override;
	AUTORTFM_DISABLE virtual void UnregisterAssetReflectionOverride(Verse::AssetReflection::IOverride* Override) override;

	AUTORTFM_DISABLE virtual void RegisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) override;
	AUTORTFM_DISABLE virtual void UnregisterInstancedAssetReflection(Verse::AssetReflection::IInstancedAsset* InstancedAsset) override;

	AUTORTFM_DISABLE virtual TOptional<FAssetManifestResult> GenerateAssetManifest(const FAssetData& Asset) const override;
	AUTORTFM_DISABLE virtual TOptional<FAssetManifestResult> GenerateAssetManifest(TConstArrayView<FAssetData> Assets) const override;
#endif // WITH_VERSE_COMPILER

	void RefreshAdditionalOverriddenDependencies(FVersePluginContentInfo& MountedPlugin) const;

	// TODO: (yiliang.siew) The `mutable` caches here are only because of the APIs being marked as `const`.
	mutable TArray<FVersePluginContentInfo> VerseMountedPlugins; // All enabled Verse plugins currently mounted

	// CachedAllVersePackages must be kept in sync.  They are only being set by GetAllVersePackages.
	mutable TSharedPtr<FVersePackages> CachedAllVersePackages;

	FOnVersePluginMountedEvent OnVersePluginMountedEvent;
	FOnVersePluginDismountedEvent OnVersePluginDismountedEvent;
	FOnEntitlementsLinkedEvent OnEntitlementsLinkedEvent;
#if WITH_VERSE_COMPILER
	FOnRequestVniJit OnRequestVniJitDelegate;
	FOnRequestVerseBuildDelegate OnRequestVerseBuildDelegate;
#endif	  // WITH_VERSE_COMPILER
	FOnIsExperimentalAllowed IsExperimentalAllowedDelegate;
	FOnRequestPluginOverriddenDependencies RequestPluginOverriddenDependenciesDelegate;
	FOnGetPluginPublishedVerseFilesDir GetPluginPublishedVerseFilesDirDelegate;

	/// Caches the GFPs that are currently in the middle of being mounted, but have not yet finished mounting
	// pre-registration.  When registered, a GFP is guaranteed to have to have it and its dependencies loaded by the
	// plugin manager. If we try to process the plugin's cooked assets before this point (i.e. at mounting time), we
	// will not get the correct result from the asset registry.
	TSet<FString> MountingGameFeaturePlugins;

	USolarisGameFeatureObserver* GFPObserver = nullptr;

#if WITH_ENGINE
	TStrongObjectPtr<USolarisVniGameFeatureObserver> VniGFPObserver;
#endif // WITH_ENGINE

	FString CurrentGameSessionId;

	/// Uploads Verse runtime error reports one at a time, in order, so the caller never waits on CrashReportClient.
	UE::Tasks::FPipe RuntimeErrorReportPipe{TEXT("VerseRuntimeErrorReports")};
	/// Reports launched on RuntimeErrorReportPipe that haven't finished uploading.
	std::atomic<int32> NumPendingRuntimeErrorReports{0};

	bool bAllModuleLoadingPhasesComplete = false;
	bool bShouldGatherCookedVersePackagesForHotReload = false;

	/// With the UObject binding on, the project's Content folder is a Verse package named after its content root, `Game`
	/// (see GatherAllVersePackages). It is mounted from the start and never unmounts, so its cooked Verse packages are
	/// looked for once, with the first plugins'.
	static constexpr const TCHAR* ProjectContentMountPointName = TEXT("Game");
	bool bProjectContentChecked = false;
	bool bProjectContentHasCookedVerse = false;

	/// This caches if a build was explicitly requested, whether from scheduling a build to run or whether a plugin was mounted.
	bool bShouldScheduleBuild = false;

	/// Plugins are frequently loaded in batches. It's much more efficient to compile once for the entire batch. Unfortunately,
	/// it's not possible to know when *all* batches have been loaded and additional batches can be requested for a variety of reasons
	/// (e.g., via the hotfix system, or a content push). When a compilation is requested via TryHandlingDeferredPlugins, we check the
	/// FSolarisVerseBuildGate and defer if a batched load is in progress. This delegate fires when the gate fully releases (which may
	/// happen any number of times) so we can drain the deferred plugins into one build.
	FDelegateHandle OnAllHoldsReleasedDelegateHandle;
};
